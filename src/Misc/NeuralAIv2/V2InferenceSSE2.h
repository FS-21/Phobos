#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace NeuralAIv2
{
	// PHV2BRN v1/v2 deterministic pure-SSE2 inference contract (zero YRPP, zero floating point)
	inline constexpr char Phv2MagicBytes[8] = { 'P', 'H', 'V', '2', 'B', 'R', 'N', '\0' };
	inline constexpr uint32_t Phv2FormatVersionV1 = 1u;
	inline constexpr uint32_t Phv2FormatVersionV2 = 2u;
	inline constexpr uint32_t Phv2FlagGraphRelBias = 0x1u;
	inline constexpr uint32_t Phv2FlagTacticalHead = 0x2u;
	inline constexpr uint32_t Phv2FlagKeyMask = 0x4u;
	inline constexpr uint32_t Phv2FlagsV2Mask = Phv2FlagGraphRelBias | Phv2FlagTacticalHead | Phv2FlagKeyMask;
	inline constexpr size_t Phv2HeaderSize = 128u;
	inline constexpr size_t Phv2MaxFileSize = 16u * 1024u * 1024u;

	inline constexpr int32_t Phv2ActShift = 10;
	inline constexpr int32_t Phv2ActOne = 1024;
	inline constexpr int16_t Phv2ActMax = 16383;
	inline constexpr int16_t Phv2ActMin = -16383;
	inline constexpr int64_t Phv2Log2eQ30 = 1549082005LL;
	inline constexpr uint64_t Phv2RmsEpsQ20 = 10ULL;
	inline constexpr int32_t Phv2MulMax = 0x3FFFFFFF;
	inline constexpr uint8_t Phv2ShiftMax = 48u;
	inline constexpr int32_t Phv2BiasMax = 1073741824;
	inline constexpr int32_t Phv2GraphBiasMax = 524288;
	inline constexpr int32_t Phv2TempInvMax = 4194304;
	inline constexpr int32_t Phv2ProbOneQ30 = 1073741824;

	inline constexpr int32_t Phv2MaxSpatialNodes = 24;
	inline constexpr int32_t Phv2NumForceRoles = 14;
	inline constexpr int32_t Phv2NumPrimitives = 12;
	inline constexpr int32_t Phv2NumForceFracs = 4;
	inline constexpr int32_t Phv2NumPostures = 4;
	inline constexpr int32_t Phv2NumProdQueues = 5;
	inline constexpr int32_t Phv2MaxTickCands = 128;
	inline constexpr uint8_t Phv2CommanderQueueId = 5u;
	inline constexpr uint8_t Phv2TokenTypeEmpty = 7u;
	inline constexpr uint8_t Phv2InvalidNode = 255u;

	inline constexpr uint16_t Phv2MinDModel = 16u;
	inline constexpr uint16_t Phv2MaxDModel = 336u;
	inline constexpr uint16_t Phv2MaxLatents = 16u;
	inline constexpr uint16_t Phv2MaxLayers = 8u;
	inline constexpr uint16_t Phv2MaxHeads = 16u;
	inline constexpr uint16_t Phv2MinDHead = 16u;
	inline constexpr uint16_t Phv2MaxDHead = 128u;
	inline constexpr uint16_t Phv2MinDHeadGraph = 8u;
	inline constexpr uint16_t Phv2MaxExperts = 32u;
	inline constexpr uint16_t Phv2MaxTopK = 4u;
	inline constexpr uint16_t Phv2MinDFf = 16u;
	inline constexpr uint16_t Phv2MaxDFf = 1024u;
	inline constexpr uint16_t Phv2MinDScore = 16u;
	inline constexpr uint16_t Phv2MaxDScore = 512u;
	inline constexpr uint16_t Phv2MaxInputDim = 1024u;
	inline constexpr uint16_t Phv2MaxCandDyn = 256u;
	inline constexpr uint16_t Phv2MaxSeqTokens = 63u;
	inline constexpr uint16_t Phv2MaxTokTypes = 16u;
	inline constexpr uint16_t Phv2MaxQueues = 16u;
	inline constexpr uint16_t Phv2MaxCandidates = 96u;
	inline constexpr int Phv2NumPolicySlots = 2;

	enum class Phv2Refusal : uint8_t
	{
		None = 0,
		Unreadable = 1,
		Magic = 2,
		SizeMismatch = 3,
		HashMismatch = 4,
		ReservedNonZero = 5,
		Dimensions = 6,
		Calibration = 7,
		TruncatedOrExtra = 8,
		WeightBounds = 9,
		SchemaMismatch = 10
	};

	enum class Phv2Error : uint8_t
	{
		None = 0,
		NotLoaded = 1,
		InvalidQueue = 2,
		InvalidSequence = 3,
		InvalidCandidates = 4,
		InputBounds = 5
	};

	enum class Phv2Backend : uint8_t
	{
		Scalar = 0,
		SSE2 = 1
	};

	// Exact 257-entry exponential decay table: round(2^30 * 2^(-k/256))
	inline constexpr int32_t Phv2PowerTable[257] =
	{
		1073741824, 1070838486, 1067942999, 1065055341, 1062175491, 1059303428, 1056439131, 1053582579,
		1050733751, 1047892626, 1045059183, 1042233401, 1039415261, 1036604740, 1033801819, 1031006477,
		1028218693, 1025438448, 1022665720, 1019900489, 1017142735, 1014392438, 1011649578, 1008914134,
		1006186087, 1003465416, 1000752102,  998046124,  995347464,  992656100,  989972014,  987295185,
		 984625594,  981963222,  979308048,  976660054,  974019220,  971385527,  968758955,  966139485,
		 963527098,  960921775,  958323496,  955732243,  953147997,  950570738,  948000448,  945437108,
		 942880699,  940331203,  937788600,  935252872,  932724001,  930201967,  927686753,  925178340,
		 922676710,  920181844,  917693724,  915212331,  912737649,  910269657,  907808339,  905353676,
		 902905651,  900464244,  898029440,  895601218,  893179563,  890764456,  888355878,  885953814,
		 883558244,  881169153,  878786521,  876410331,  874040567,  871677210,  869320244,  866969651,
		 864625413,  862287515,  859955938,  857630665,  855311680,  852998965,  850692504,  848392279,
		 846098274,  843810471,  841528855,  839253408,  836984114,  834720956,  832463917,  830212982,
		 827968132,  825729353,  823496627,  821269938,  819049271,  816834607,  814625932,  812423229,
		 810226483,  808035676,  805850792,  803671817,  801498734,  799331526,  797170178,  795014675,
		 792865000,  790721137,  788583072,  786450787,  784324269,  782203500,  780088465,  777979150,
		 775875538,  773777614,  771685363,  769598769,  767517817,  765442492,  763372778,  761308661,
		 759250125,  757197155,  755149737,  753107854,  751071493,  749040637,  747015274,  744995386,
		 742980960,  740971982,  738968435,  736970306,  734977579,  732990241,  731008277,  729031671,
		 727060411,  725094480,  723133865,  721178552,  719228525,  717283772,  715344277,  713410026,
		 711481005,  709557200,  707638598,  705725183,  703816941,  701913860,  700015924,  698123120,
		 696235434,  694352853,  692475362,  690602947,  688735596,  686873293,  685016026,  683163781,
		 681316545,  679474303,  677637043,  675804750,  673977412,  672155015,  670337545,  668524990,
		 666717336,  664914570,  663116678,  661323648,  659535466,  657752119,  655973594,  654199878,
		 652430958,  650666822,  648907455,  647152846,  645402981,  643657847,  641917433,  640181724,
		 638450708,  636724373,  635002706,  633285695,  631573326,  629865587,  628162466,  626463950,
		 624770026,  623080683,  621395908,  619715688,  618040012,  616368866,  614702239,  613040119,
		 611382493,  609729349,  608080675,  606436459,  604796689,  603161352,  601530438,  599903933,
		 598281827,  596664106,  595050760,  593441776,  591837143,  590236848,  588640881,  587049229,
		 585461881,  583878825,  582300049,  580725543,  579155293,  577589290,  576027521,  574469975,
		 572916640,  571367506,  569822560,  568281792,  566745190,  565212742,  563684439,  562160268,
		 560640218,  559124278,  557612438,  556104685,  554601009,  553101399,  551605844,  550114332,
		 548626854,  547143398,  545663953,  544188508,  542717053,  541249576,  539786068,  538326517,
		 536870912
	};

	// Exact 257-entry piecewise-linear GELU table over [-8.0, +8.0] in Q4.10
	inline constexpr int16_t Phv2GeluLut16[257] =
	{
		   0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,
		   0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,
		   0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,
		   0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,
		   0,    0,    0,    0,    0,    0,   -1,   -1,   -1,   -1,   -1,   -2,   -2,   -2,   -3,   -3,
		  -4,   -5,   -6,   -7,   -8,  -10,  -12,  -14,  -16,  -18,  -21,  -25,  -28,  -32,  -37,  -41,
		 -47,  -52,  -58,  -65,  -72,  -79,  -87,  -95, -103, -111, -119, -127, -135, -143, -150, -157,
		-162, -167, -171, -173, -174, -173, -170, -165, -158, -148, -136, -121, -103,  -82,  -58,  -30,
		   0,   34,   70,  110,  153,  199,  248,  300,  354,  411,  470,  531,  594,  659,  725,  793,
		 862,  931, 1002, 1073, 1145, 1217, 1289, 1361, 1433, 1505, 1577, 1649, 1720, 1791, 1862, 1932,
		2001, 2071, 2139, 2208, 2276, 2343, 2411, 2478, 2544, 2610, 2676, 2742, 2808, 2873, 2938, 3003,
		3068, 3133, 3197, 3262, 3326, 3390, 3455, 3519, 3583, 3647, 3711, 3776, 3840, 3904, 3968, 4032,
		4096, 4160, 4224, 4288, 4352, 4416, 4480, 4544, 4608, 4672, 4736, 4800, 4864, 4928, 4992, 5056,
		5120, 5184, 5248, 5312, 5376, 5440, 5504, 5568, 5632, 5696, 5760, 5824, 5888, 5952, 6016, 6080,
		6144, 6208, 6272, 6336, 6400, 6464, 6528, 6592, 6656, 6720, 6784, 6848, 6912, 6976, 7040, 7104,
		7168, 7232, 7296, 7360, 7424, 7488, 7552, 7616, 7680, 7744, 7808, 7872, 7936, 8000, 8064, 8128,
		8192
	};

	inline uint64_t Phv2Fnv1a64(const void* pData, size_t size, uint64_t hash = 0xcbf29ce484222325ULL) noexcept
	{
		const uint8_t* p = static_cast<const uint8_t*>(pData);

		for (size_t i = 0u; i < size; ++i)
		{
			hash ^= p[i];
			hash *= 0x100000001b3ULL;
		}

		return hash;
	}

	inline uint64_t Phv2SplitMix64(uint64_t x) noexcept
	{
		x += 0x9e3779b97f4a7c15ULL;
		x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
		x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
		return x ^ (x >> 31);
	}

	inline uint64_t Phv2RngKey(uint64_t seed, uint8_t house, uint32_t step, uint32_t factorId) noexcept
	{
		return seed
			^ (static_cast<uint64_t>(house) << 48)
			^ (static_cast<uint64_t>(step) << 16)
			^ static_cast<uint64_t>(factorId);
	}

	inline int64_t Phv2RoundShift64(int64_t value, int shift) noexcept
	{
		if (shift <= 0)
			return value;

		if (shift >= 64)
			return 0;

		if (shift == 63)
			return ((value >> 62) + 1) >> 1;

		return (value >> shift) + ((value >> (shift - 1)) & 1);
	}

	inline int16_t Phv2ClampAct(int64_t value) noexcept
	{
		if (value > Phv2ActMax)
			return Phv2ActMax;

		if (value < Phv2ActMin)
			return Phv2ActMin;

		return static_cast<int16_t>(value);
	}

	inline int32_t Phv2SatI32(int64_t value) noexcept
	{
		if (value > INT32_MAX)
			return INT32_MAX;

		if (value < INT32_MIN)
			return INT32_MIN;

		return static_cast<int32_t>(value);
	}

	inline int64_t Phv2RoundDivide64(int64_t num, int64_t den) noexcept
	{
		int64_t q = num / den;
		const int64_t r = num % den;
		const int64_t absR = r < 0 ? -r : r;

		if (absR >= den - absR)
			q += (num < 0) ? -1 : 1;

		return q;
	}

	inline uint32_t Phv2ISqrt64(uint64_t n) noexcept
	{
		if (n == 0ULL)
			return 0u;

		uint64_t res = 0ULL;
		uint64_t bit = 1ULL << 62;

		if (n < (1ULL << 32))
			bit = 1ULL << 30;
		else if (n < (1ULL << 48))
			bit = 1ULL << 46;

		while (bit > n)
			bit >>= 2;

		while (bit != 0ULL)
		{
			if (n >= res + bit)
			{
				n -= res + bit;
				res = (res >> 1) + bit;
			}
			else
			{
				res >>= 1;
			}

			bit >>= 2;
		}

		return static_cast<uint32_t>(res);
	}

	inline int64_t Phv2Exp2NegQ30(int64_t w) noexcept
	{
		if (w < 0)
			w = 0;

		const int64_t whole = w >> 16;

		if (whole >= 31)
			return 0;

		const int32_t fraction = static_cast<int32_t>(w & 0xFFFF);
		const int32_t index = fraction >> 8;
		const int32_t low = fraction & 0xFF;
		const int32_t high = Phv2PowerTable[index];
		const int32_t delta = (Phv2PowerTable[index + 1] - high) * low;
		const int32_t value = high + (((delta >> 7) + 1) >> 1);
		const int32_t sh = static_cast<int32_t>(whole);

		if (sh == 0)
			return static_cast<int64_t>(value);

		return static_cast<int64_t>(((value >> (sh - 1)) + 1) >> 1);
	}

	inline int16_t Phv2GeluQ10(int16_t x) noexcept
	{
		const uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(x) + 8192);

		if (u < 16384u)
		{
			const uint32_t idx = u >> 6;
			const int32_t rem = static_cast<int32_t>(u & 63u);
			const int32_t y0 = Phv2GeluLut16[idx];
			const int32_t y1 = Phv2GeluLut16[idx + 1];
			const int32_t prod = (y1 - y0) * rem;
			return static_cast<int16_t>(y0 + (((prod >> 5) + 1) >> 1));
		}

		return (x > 0) ? x : static_cast<int16_t>(0);
	}

	inline int64_t Phv2ScaleLogitByTempQ16(int32_t logitQ16, int32_t exploreTempQ16) noexcept
	{
		int64_t z = static_cast<int64_t>(logitQ16);

		if (z > 33554432LL)
			z = 33554432LL;
		else if (z < -33554432LL)
			z = -33554432LL;

		return Phv2RoundDivide64(z * 65536LL, static_cast<int64_t>(exploreTempQ16));
	}

	inline int32_t Phv2SampleCategoricalQ30(
		const int32_t* pLogits,
		uint64_t legalMask,
		int32_t nItems,
		int32_t exploreTempQ16,
		uint64_t key,
		int32_t& outProbQ30) noexcept
	{
		int32_t best = -1;

		for (int32_t j = 0; j < nItems; ++j)
		{
			if (!((legalMask >> static_cast<uint32_t>(j)) & 1ULL))
				continue;

			if (best == -1 || pLogits[j] > pLogits[best])
				best = j;
		}

		if (best == -1)
		{
			outProbQ30 = Phv2ProbOneQ30;
			return -1;
		}

		if (exploreTempQ16 <= 0)
		{
			outProbQ30 = Phv2ProbOneQ30;
			return best;
		}

		const int32_t zMax = pLogits[best];
		uint64_t eVals[Phv2MaxCandidates];
		uint64_t sumE = 0ULL;

		for (int32_t j = 0; j < nItems; ++j)
		{
			if (!((legalMask >> static_cast<uint32_t>(j)) & 1ULL))
			{
				eVals[j] = 0ULL;
				continue;
			}

			int64_t gap = static_cast<int64_t>(zMax) - static_cast<int64_t>(pLogits[j]);

			if (gap > 33554432LL)
				gap = 33554432LL;

			int64_t scaled = Phv2RoundDivide64(gap * 65536LL, static_cast<int64_t>(exploreTempQ16));

			if (scaled > 2097152LL)
				scaled = 2097152LL;

			const uint64_t ev = static_cast<uint64_t>(Phv2Exp2NegQ30(Phv2RoundShift64(scaled * Phv2Log2eQ30, 30)));
			eVals[j] = ev;
			sumE += ev;
		}

		const uint64_t u = Phv2SplitMix64(key) % sumE;
		uint64_t running = 0ULL;
		int32_t chosen = best;

		for (int32_t j = 0; j < nItems; ++j)
		{
			if (!((legalMask >> static_cast<uint32_t>(j)) & 1ULL))
				continue;

			running += eVals[j];

			if (running > u)
			{
				chosen = j;
				break;
			}
		}

		uint64_t pQ30 = ((eVals[chosen] << 30) + (sumE >> 1)) / sumE;

		if (pQ30 < 1ULL)
			pQ30 = 1ULL;

		if (pQ30 > static_cast<uint64_t>(Phv2ProbOneQ30))
			pQ30 = static_cast<uint64_t>(Phv2ProbOneQ30);

		outProbQ30 = static_cast<int32_t>(pQ30);
		return chosen;
	}

	struct Phv2ModelHeader
	{
		uint32_t Version { 0u };
		uint32_t Flags { 0u };
		uint32_t TotalBytes { 0u };
		uint32_t ArchId { 0u };
		uint64_t PayloadFnv1a64 { 0ULL };
		uint64_t FeatureSchemaHash { 0ULL };
		uint64_t RulesSignature { 0ULL };
		uint64_t Seed { 0ULL };

		uint16_t DModel { 0u };
		uint16_t NLatents { 0u };
		uint16_t NLayers { 0u };
		uint16_t NHeads { 0u };
		uint16_t NExperts { 0u };
		uint16_t TopK { 0u };
		uint16_t DFf { 0u };
		uint16_t DScoreHidden { 0u };
		uint16_t DSitIn { 0u };
		uint16_t DTokIn { 0u };
		uint16_t DCandStatic { 0u };
		uint16_t DCandDyn { 0u };
		uint16_t MaxSeqTokens { 0u };
		uint16_t NTokTypes { 0u };
		uint16_t NQueues { 0u };
		uint16_t MaxCandidates { 0u };

		int32_t TemperatureInvQ16 { 65536 };
		int32_t TauQ16 { 32768 };

		uint16_t DHead() const noexcept
		{
			return NHeads > 0u ? static_cast<uint16_t>(DModel / NHeads) : 0u;
		}

		uint16_t DGraph() const noexcept
		{
			return (Version == Phv2FormatVersionV2 && (Flags & Phv2FlagGraphRelBias) != 0u)
				? static_cast<uint16_t>(DModel / 2u) : 0u;
		}

		uint16_t DHeadGraph() const noexcept
		{
			return (NHeads > 0u && DGraph() > 0u) ? static_cast<uint16_t>(DGraph() / NHeads) : 0u;
		}

		bool HasGraphRelBias() const noexcept
		{
			return Version == Phv2FormatVersionV2 && (Flags & Phv2FlagGraphRelBias) != 0u;
		}

		bool HasTacticalHead() const noexcept
		{
			return Version == Phv2FormatVersionV2 && (Flags & Phv2FlagTacticalHead) != 0u;
		}

		bool HasKeyMask() const noexcept
		{
			return Version == Phv2FormatVersionV2 && (Flags & Phv2FlagKeyMask) != 0u;
		}
	};

	struct Phv2ChannelQuant
	{
		int32_t Mul { 0 };
		int32_t Shift { 0 };
		int32_t BiasPlus32_32 { 0 };
		int32_t Pad { 0 };
		int64_t RoundAdd { 0 };
		uint64_t SignShift { 0ULL };
		int64_t Bias64 { 0 };
		int64_t BiasPlus32 { 0 };
	};

	struct Phv2QLinearLayer
	{
		int32_t InFeatures { 0 };
		int32_t OutFeatures { 0 };
		std::vector<int8_t> Weight;
		std::vector<int32_t> Mul;
		std::vector<uint8_t> Shift;
		std::vector<int32_t> Bias;
		std::vector<Phv2ChannelQuant> ChQuant;
		bool FastClampSafe { false };
		bool FastI32Safe { false };
	};

	struct Phv2ExpertPair
	{
		Phv2QLinearLayer W1;
		Phv2QLinearLayer W2;
	};

	struct Phv2BackboneLayer
	{
		std::vector<int16_t> AttnNorm;
		Phv2QLinearLayer AttnWq;
		Phv2QLinearLayer AttnWk;
		Phv2QLinearLayer AttnWv;
		Phv2QLinearLayer AttnWo;

		std::vector<int16_t> FfnNorm;
		Phv2QLinearLayer MoeRouter;
		std::vector<Phv2ExpertPair> Experts;
	};

	class Phv2Workspace;

	class Phv2Model
	{
	public:
		Phv2Refusal Load(
			const uint8_t* pBytes,
			size_t size,
			uint64_t expectedSchemaHash = 0ULL,
			uint64_t expectedRulesSignature = 0ULL) noexcept;

		void Clear() noexcept;

		bool IsLoaded() const noexcept { return this->Loaded; }
		const Phv2ModelHeader& Header() const noexcept { return this->Head; }
		size_t ParamCount() const noexcept { return this->TotalParams; }
		int64_t InvSqrtDHeadQ30() const noexcept { return this->InvSqrtDHead; }
		int64_t InvSqrtDHeadGraphQ30() const noexcept { return this->InvSqrtDHeadG; }
		int64_t InvSqrtDModelQ30() const noexcept { return this->InvSqrtDModel; }

	private:
		friend class Phv2Workspace;

		bool Loaded { false };
		Phv2ModelHeader Head {};
		size_t TotalParams { 0u };
		int64_t InvSqrtDHead { 0 };
		int64_t InvSqrtDHeadG { 0 };
		int64_t InvSqrtDModel { 0 };

		std::vector<int16_t> QueueEmb;
		std::vector<int16_t> TokTypeEmb;
		std::vector<int16_t> TokPosEmb;
		std::vector<int16_t> LatentsInit;

		Phv2QLinearLayer SitFc1;
		Phv2QLinearLayer SitFc2;
		Phv2QLinearLayer TokProj;

		std::vector<int16_t> PercQNorm;
		std::vector<int16_t> PercKvNorm;
		Phv2QLinearLayer PercWq;
		Phv2QLinearLayer PercWk;
		Phv2QLinearLayer PercWv;
		Phv2QLinearLayer PercWo;

		std::vector<Phv2BackboneLayer> Layers;
		std::vector<int16_t> FinalNorm;

		Phv2QLinearLayer CandStaticProj;
		Phv2QLinearLayer CandDynProj;
		std::vector<int16_t> CandNorm;
		Phv2QLinearLayer HeadWk;
		Phv2QLinearLayer HeadWv;
		Phv2QLinearLayer ScoreFc1;
		Phv2QLinearLayer ScoreFc2;

		std::vector<int16_t> GraphNorm;
		std::vector<int32_t> GraphEdgeBias;
		Phv2QLinearLayer GraphWq;
		Phv2QLinearLayer GraphWk;
		Phv2QLinearLayer GraphWv;
		Phv2QLinearLayer GraphWo;

		Phv2QLinearLayer TacPrimFc;
		std::vector<int16_t> TacPrimEmb;
		Phv2QLinearLayer TacNodeWq;
		Phv2QLinearLayer TacNodeWk;
		std::vector<int32_t> TacNodeBias;
		Phv2QLinearLayer TacSubFc1;
		Phv2QLinearLayer TacRoleWq;
		Phv2QLinearLayer TacRoleWk;
		std::vector<int32_t> TacRoleBias;
		Phv2QLinearLayer TacFracFc;
		Phv2QLinearLayer TacPostureFc;
	};

	struct Phv2PickInput
	{
		uint8_t QueueId { 0u };
		const int16_t* SitIn { nullptr };
		int32_t NumSeq { 0 };
		const int16_t* SeqTokens { nullptr };
		const uint8_t* SeqTypes { nullptr };
		int32_t NumCand { 0 };
		const int16_t* CandStatic { nullptr };
		const int16_t* CandStaticPrecomputed { nullptr };
		const int16_t* CandDyn { nullptr };
	};

	struct Phv2Answer
	{
		std::array<int32_t, Phv2MaxCandidates> ScoresQ16 {};
		int32_t BestIndex { -1 };
		int32_t ConfidenceQ16 { 0 };
		Phv2Error Err { Phv2Error::None };
	};

	using Phv2ResolveNodeMaskFn = uint32_t(*)(uint8_t primId, void* pUser) noexcept;
	using Phv2ResolveSubMasksFn = void(*)(
		uint8_t primId,
		uint8_t nodeId,
		uint16_t& outRoleMask,
		uint8_t& outFracMask,
		uint8_t& outPostureMask,
		bool& outUnitRequired,
		void* pUser) noexcept;

	struct Phv2TickInputV2
	{
		const int16_t* SitIn { nullptr };
		int32_t NumSeq { 0 };
		const int16_t* SeqTokens { nullptr };
		const uint8_t* SeqTypes { nullptr };
		uint8_t NodeCount { 0u };
		const uint16_t* EdgeMatrix { nullptr };

		std::array<int32_t, Phv2NumProdQueues> QueueCandCount {};
		const int16_t* CandStatic { nullptr };
		const int16_t* CandStaticPrecomputed { nullptr };
		const int16_t* CandDyn { nullptr };

		bool RunTactical { true };
		uint16_t LegalPrimMask { 0x0FFFu };
		uint32_t LegalNodeMask { 0x00FFFFFFu };
		uint16_t LegalRoleMask { 0x3FFFu };
		uint8_t LegalFracMask { 0x0Fu };
		uint8_t LegalPostureMask { 0x0Fu };
		bool UnitRequired { true };

		// Optional conditional legality resolvers invoked after Head 1 and Head 2
		Phv2ResolveNodeMaskFn ResolveNodeMask { nullptr };
		Phv2ResolveSubMasksFn ResolveSubMasks { nullptr };
		void* MaskUser { nullptr };

		int32_t ExploreTempQ16 { 0 };
		uint64_t ExploreSeed { 0ULL };
		uint8_t HouseIndex { 0u };
		uint32_t EpisodeStep { 0u };
	};

	struct Phv2TickAnswerV2
	{
		std::array<int32_t, Phv2MaxTickCands> ProdScoresQ16 {};
		std::array<int32_t, Phv2NumProdQueues> ProdChosen { -1, -1, -1, -1, -1 };
		std::array<int32_t, Phv2NumProdQueues> ProdProbQ30 { Phv2ProbOneQ30, Phv2ProbOneQ30, Phv2ProbOneQ30, Phv2ProbOneQ30, Phv2ProbOneQ30 };
		std::array<int32_t, Phv2NumProdQueues> ProdConfQ16 {};
		int32_t TotalCands { 0 };

		std::array<int32_t, Phv2NumPrimitives> PrimLogitsQ16 {};
		std::array<int32_t, Phv2MaxSpatialNodes> NodeLogitsQ16 {};
		std::array<int32_t, Phv2NumForceRoles> RoleLogitsQ16 {};
		std::array<int32_t, Phv2NumForceFracs> FracLogitsQ16 {};
		std::array<int32_t, Phv2NumPostures> PostureLogitsQ16 {};

		uint8_t TacPrim { 0u };
		uint8_t TacNode { Phv2InvalidNode };
		uint16_t TacRoleMask { 0u };
		uint8_t TacFrac { 0u };
		uint8_t TacPosture { 0u };
		uint8_t ActiveFactorMask { 0u };

		uint16_t EffPrimMask { 0u };
		uint32_t EffNodeMask { 0u };
		uint16_t EffRoleMask { 0u };
		uint8_t EffFracMask { 0u };
		uint8_t EffPostureMask { 0u };

		int32_t TacProbPrimQ30 { Phv2ProbOneQ30 };
		int32_t TacProbNodeQ30 { Phv2ProbOneQ30 };
		std::array<int32_t, Phv2NumForceRoles> TacProbRoleQ30 {};
		int32_t TacProbFracQ30 { Phv2ProbOneQ30 };
		int32_t TacProbPostureQ30 { Phv2ProbOneQ30 };

		Phv2Error Err { Phv2Error::None };
	};

	class Phv2Workspace
	{
	public:
		void Reserve(const Phv2Model& model) noexcept;

		Phv2Error PrecomputeCandidateStatic(
			const Phv2Model& model,
			const int16_t* pCandStatic,
			int32_t numTypes,
			int16_t* pOutEmb,
			Phv2Backend backend = Phv2Backend::SSE2) const noexcept;

		Phv2Answer Run(
			const Phv2Model& model,
			const Phv2PickInput& input,
			Phv2Backend backend = Phv2Backend::SSE2,
			int16_t* pOutLatentsFinalQ10 = nullptr) noexcept;

		Phv2TickAnswerV2 RunTickV2(
			const Phv2Model& model,
			const Phv2TickInputV2& input,
			Phv2Backend backend = Phv2Backend::SSE2,
			int16_t* pOutLatentsFinalQ10 = nullptr) noexcept;

	private:
		void EnsureCapacity(const Phv2Model& model) noexcept;

		int32_t CapD { 0 };
		int32_t CapL { 0 };
		int32_t CapNIn { 0 };
		int32_t CapCand { 0 };
		int32_t CapDFf { 0 };
		int32_t CapDScore { 0 };
		int32_t CapExperts { 0 };
		int32_t CapTopK { 0 };

		std::vector<int16_t> Tokens;
		std::vector<int16_t> ActiveTokIn;
		std::vector<int16_t> ActiveTokens;
		std::vector<int16_t> SitTmp;
		std::vector<int16_t> TokProjTmp;
		std::vector<int16_t> Latents;
		std::vector<int16_t> LatentsFinal;
		std::vector<int16_t> NormBufA;
		std::vector<int16_t> NormBufB;
		std::vector<int16_t> QBuf;
		std::vector<int16_t> KBuf;
		std::vector<int16_t> VBuf;
		std::vector<int16_t> CtxBuf;
		std::vector<int16_t> OutBuf;

		std::vector<int32_t> RouterLogits;
		std::vector<int16_t> MoeIn;
		std::vector<int16_t> MoeFf;
		std::vector<int16_t> MoeOut;
		std::vector<int16_t> ExpOutputs;

		std::vector<int16_t> CandStatBuf;
		std::vector<int16_t> CandDynBuf;
		std::vector<int16_t> CandNormBuf;
		std::vector<int16_t> ScoreFeatBuf;
		std::vector<int16_t> ScoreHidBuf;
		std::vector<int32_t> ScoreOutBuf;

		std::vector<int16_t> TacG;
		std::vector<int16_t> TacCtxP;
		std::vector<int16_t> TacFeatPn;
		std::vector<int16_t> TacCtxPn;
		std::vector<int16_t> TacQ;
		std::vector<int16_t> TacK;
		std::vector<int16_t> TacRoleIn;
	};

	const char* Phv2RefusalName(Phv2Refusal r) noexcept;
	const char* Phv2ErrorName(Phv2Error e) noexcept;

	// Runtime 2-policy-slot convenience API for V2Lifecycle and V2Commander
	bool LoadPolicySlotModel(
		int policySlot,
		const uint8_t* pBytes,
		size_t size,
		uint8_t& outRefusalCode,
		uint64_t expectedSchemaHash = 0ULL,
		uint64_t expectedRulesSignature = 0ULL) noexcept;
	void UnloadPolicySlotModel(int policySlot) noexcept;
	void UnloadAllPolicySlotModels() noexcept;
	bool IsPolicySlotModelLoaded(int policySlot) noexcept;
	const Phv2Model* GetPolicySlotModel(int policySlot) noexcept;
	Phv2Workspace& GetSharedInferenceWorkspace() noexcept;
	Phv2Error PrecomputePolicySlotStatic(
		int policySlot,
		const int16_t* pCandStatic,
		int32_t numTypes,
		int16_t* pOutEmb) noexcept;
	Phv2TickAnswerV2 RunPolicySlotTickV2(
		int policySlot,
		const Phv2TickInputV2& input,
		Phv2Backend backend = Phv2Backend::SSE2,
		int16_t* pOutLatentsQ10 = nullptr) noexcept;
}
