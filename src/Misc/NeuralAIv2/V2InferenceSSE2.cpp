#include "V2InferenceSSE2.h"

#include <emmintrin.h>
#include <intrin.h>

#include <algorithm>
#include <cstring>

namespace NeuralAIv2
{
	namespace
	{
		Phv2Model PolicySlotModels[Phv2NumPolicySlots];
		Phv2Workspace SharedWorkspace;

		inline uint16_t ReadU16(const uint8_t* p) noexcept
		{
			return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
		}

		inline int16_t ReadI16(const uint8_t* p) noexcept
		{
			return static_cast<int16_t>(ReadU16(p));
		}

		inline uint32_t ReadU32(const uint8_t* p) noexcept
		{
			return static_cast<uint32_t>(p[0])
				| (static_cast<uint32_t>(p[1]) << 8)
				| (static_cast<uint32_t>(p[2]) << 16)
				| (static_cast<uint32_t>(p[3]) << 24);
		}

		inline int32_t ReadI32(const uint8_t* p) noexcept
		{
			return static_cast<int32_t>(ReadU32(p));
		}

		inline uint64_t ReadU64(const uint8_t* p) noexcept
		{
			return static_cast<uint64_t>(ReadU32(p)) | (static_cast<uint64_t>(ReadU32(p + 4)) << 32);
		}

		class ByteReader
		{
		public:
			ByteReader(const uint8_t* pData, size_t size) noexcept : Data(pData), Size(size)
			{
			}

			const uint8_t* Take(size_t count) noexcept
			{
				if (count > this->Size - this->Pos)
					return nullptr;

				const uint8_t* pResult = this->Data + this->Pos;
				this->Pos += count;
				return pResult;
			}

			size_t Remaining() const noexcept
			{
				return this->Size - this->Pos;
			}

		private:
			const uint8_t* Data;
			size_t Size;
			size_t Pos { 0u };
		};

		__forceinline uint64_t RoundDivideU64(uint64_t num, uint64_t den) noexcept
		{
			return (num + (den >> 1)) / den;
		}

		__forceinline int64_t RoundShift64Fast(int64_t val, uint8_t shift) noexcept
		{
			if (shift == 0u)
				return val;

			const uint64_t sign64 = 1ULL << 63;
			const uint64_t roundAdd = 1ULL << (shift - 1u);
			const uint64_t u = (static_cast<uint64_t>(val) + roundAdd) ^ sign64;
			return static_cast<int64_t>((u >> shift) - (sign64 >> shift));
		}

		__forceinline int16_t ClampAct32(int32_t value) noexcept
		{
			if (value > Phv2ActMax)
				return Phv2ActMax;

			if (value < Phv2ActMin)
				return Phv2ActMin;

			return static_cast<int16_t>(value);
		}

		__forceinline int16_t RequantAct(int32_t dot, int32_t mul, uint8_t shift, int32_t bias) noexcept
		{
			const int64_t prod = __emul(dot, mul);
			const int64_t q16 = RoundShift64Fast(prod, shift) + static_cast<int64_t>(bias);
			return Phv2ClampAct(((q16 >> 5) + 1) >> 1);
		}

		__forceinline int32_t RequantLogit(int32_t dot, int32_t mul, uint8_t shift, int32_t bias) noexcept
		{
			const int64_t prod = __emul(dot, mul);
			const int64_t q16 = RoundShift64Fast(prod, shift) + static_cast<int64_t>(bias);
			return Phv2SatI32(q16);
		}

		template <bool OutputLogit, int FastMode, typename OutT>
		__forceinline void RequantQuadSameChannelSSE2(
			__m128i a0, __m128i a1, __m128i a2, __m128i a3,
			const Phv2ChannelQuant* pCq,
			OutT& out0, OutT& out1, OutT& out2, OutT& out3) noexcept
		{
			const __m128i t0 = _mm_unpacklo_epi32(a0, a1);
			const __m128i t1 = _mm_unpacklo_epi32(a2, a3);
			const __m128i t2 = _mm_unpackhi_epi32(a0, a1);
			const __m128i t3 = _mm_unpackhi_epi32(a2, a3);
			const __m128i s0 = _mm_add_epi32(_mm_unpacklo_epi64(t0, t1), _mm_unpackhi_epi64(t0, t1));
			const __m128i s1 = _mm_add_epi32(_mm_unpacklo_epi64(t2, t3), _mm_unpackhi_epi64(t2, t3));
			const __m128i dots4 = _mm_add_epi32(s0, s1);

			const __m128i d01 = _mm_shuffle_epi32(dots4, _MM_SHUFFLE(1, 1, 0, 0));
			const __m128i d23 = _mm_shuffle_epi32(dots4, _MM_SHUFFLE(3, 3, 2, 2));

			const __m128i mLo = _mm_cvtsi32_si128(pCq->Mul);
			const __m128i mulv = _mm_unpacklo_epi64(mLo, mLo);
			const __m128i sign64 = _mm_set_epi32(static_cast<int32_t>(0x80000000u), 0, static_cast<int32_t>(0x80000000u), 0);
			const __m128i rAddLo = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq->RoundAdd));
			const __m128i rAdd = _mm_unpacklo_epi64(rAddLo, rAddLo);
			const __m128i sShLo = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq->SignShift));
			const __m128i sSh = _mm_unpacklo_epi64(sShLo, sShLo);
			const __m128i shCnt = _mm_cvtsi32_si128(pCq->Shift);

			const __m128i p01 = _mm_sub_epi64(_mm_mul_epu32(d01, mulv), _mm_slli_epi64(_mm_and_si128(_mm_srai_epi32(d01, 31), mulv), 32));
			const __m128i sc01 = _mm_sub_epi64(_mm_srl_epi64(_mm_xor_si128(_mm_add_epi64(p01, rAdd), sign64), shCnt), sSh);

			const __m128i p23 = _mm_sub_epi64(_mm_mul_epu32(d23, mulv), _mm_slli_epi64(_mm_and_si128(_mm_srai_epi32(d23, 31), mulv), 32));
			const __m128i sc23 = _mm_sub_epi64(_mm_srl_epi64(_mm_xor_si128(_mm_add_epi64(p23, rAdd), sign64), shCnt), sSh);

			if constexpr (!OutputLogit && FastMode == 2)
			{
				const __m128i z01 = _mm_shuffle_epi32(sc01, _MM_SHUFFLE(2, 0, 2, 0));
				const __m128i z23 = _mm_shuffle_epi32(sc23, _MM_SHUFFLE(2, 0, 2, 0));
				const __m128i s4 = _mm_unpacklo_epi64(z01, z23);
				const __m128i b4 = _mm_set1_epi32(pCq->BiasPlus32_32);
				const __m128i y4 = _mm_srai_epi32(_mm_add_epi32(s4, b4), 6);
				const __m128i y16 = _mm_packs_epi32(y4, y4);
				const __m128i clamped = _mm_max_epi16(_mm_set1_epi16(Phv2ActMin), _mm_min_epi16(_mm_set1_epi16(Phv2ActMax), y16));
				const uint32_t loPair = static_cast<uint32_t>(_mm_cvtsi128_si32(clamped));
				const uint32_t hiPair = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_srli_epi64(clamped, 32)));
				out0 = static_cast<int16_t>(loPair & 0xFFFFu);
				out1 = static_cast<int16_t>(loPair >> 16);
				out2 = static_cast<int16_t>(hiPair & 0xFFFFu);
				out3 = static_cast<int16_t>(hiPair >> 16);
			}
			else
			{
				const __m128i bLo = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(OutputLogit ? &pCq->Bias64 : &pCq->BiasPlus32));
				const __m128i bVec = _mm_unpacklo_epi64(bLo, bLo);
				const __m128i q01 = _mm_add_epi64(sc01, bVec);
				const __m128i q23 = _mm_add_epi64(sc23, bVec);

				if constexpr (OutputLogit)
				{
					int64_t l01[2];
					int64_t l23[2];
					_mm_storeu_si128(reinterpret_cast<__m128i*>(l01), q01);
					_mm_storeu_si128(reinterpret_cast<__m128i*>(l23), q23);
					out0 = Phv2SatI32(l01[0]);
					out1 = Phv2SatI32(l01[1]);
					out2 = Phv2SatI32(l23[0]);
					out3 = Phv2SatI32(l23[1]);
				}
				else
				{
					const __m128i signShr6 = _mm_set_epi32(0x02000000, 0, 0x02000000, 0);
					const __m128i y01 = _mm_sub_epi64(_mm_srli_epi64(_mm_xor_si128(q01, sign64), 6), signShr6);
					const __m128i y23 = _mm_sub_epi64(_mm_srli_epi64(_mm_xor_si128(q23, sign64), 6), signShr6);

					if constexpr (FastMode >= 1)
					{
						const __m128i z01 = _mm_shuffle_epi32(y01, _MM_SHUFFLE(2, 0, 2, 0));
						const __m128i z23 = _mm_shuffle_epi32(y23, _MM_SHUFFLE(2, 0, 2, 0));
						const __m128i y4_32 = _mm_unpacklo_epi64(z01, z23);
						const __m128i y16 = _mm_packs_epi32(y4_32, y4_32);
						const __m128i clamped = _mm_max_epi16(_mm_set1_epi16(Phv2ActMin), _mm_min_epi16(_mm_set1_epi16(Phv2ActMax), y16));
						const uint32_t loPair = static_cast<uint32_t>(_mm_cvtsi128_si32(clamped));
						const uint32_t hiPair = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_srli_epi64(clamped, 32)));
						out0 = static_cast<int16_t>(loPair & 0xFFFFu);
						out1 = static_cast<int16_t>(loPair >> 16);
						out2 = static_cast<int16_t>(hiPair & 0xFFFFu);
						out3 = static_cast<int16_t>(hiPair >> 16);
					}
					else
					{
						int64_t l01[2];
						int64_t l23[2];
						_mm_storeu_si128(reinterpret_cast<__m128i*>(l01), y01);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(l23), y23);
						out0 = Phv2ClampAct(l01[0]);
						out1 = Phv2ClampAct(l01[1]);
						out2 = Phv2ClampAct(l23[0]);
						out3 = Phv2ClampAct(l23[1]);
					}
				}
			}
		}

		template <bool OutputLogit, int FastMode, typename OutT>
		__forceinline void RequantQuadDiffChannelSSE2(
			__m128i a0, __m128i a1, __m128i a2, __m128i a3,
			const Phv2ChannelQuant* pCq,
			OutT* pOut) noexcept
		{
			const __m128i t0 = _mm_unpacklo_epi32(a0, a1);
			const __m128i t1 = _mm_unpacklo_epi32(a2, a3);
			const __m128i t2 = _mm_unpackhi_epi32(a0, a1);
			const __m128i t3 = _mm_unpackhi_epi32(a2, a3);
			const __m128i s0 = _mm_add_epi32(_mm_unpacklo_epi64(t0, t1), _mm_unpackhi_epi64(t0, t1));
			const __m128i s1 = _mm_add_epi32(_mm_unpacklo_epi64(t2, t3), _mm_unpackhi_epi64(t2, t3));
			const __m128i dots4 = _mm_add_epi32(s0, s1);

			const __m128i sign64 = _mm_set_epi32(static_cast<int32_t>(0x80000000u), 0, static_cast<int32_t>(0x80000000u), 0);

			const __m128i d01 = _mm_shuffle_epi32(dots4, _MM_SHUFFLE(1, 1, 0, 0));
			const __m128i m01 = _mm_unpacklo_epi64(_mm_cvtsi32_si128(pCq[0].Mul), _mm_cvtsi32_si128(pCq[1].Mul));
			const __m128i p01 = _mm_sub_epi64(_mm_mul_epu32(d01, m01), _mm_slli_epi64(_mm_and_si128(_mm_srai_epi32(d01, 31), m01), 32));
			const __m128i r01 = _mm_unpacklo_epi64(
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[0].RoundAdd)),
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[1].RoundAdd)));
			const __m128i ss01 = _mm_unpacklo_epi64(
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[0].SignShift)),
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[1].SignShift)));
			const __m128i vU01 = _mm_xor_si128(_mm_add_epi64(p01, r01), sign64);
			const __m128i sh0 = _mm_srl_epi64(vU01, _mm_cvtsi32_si128(pCq[0].Shift));
			const __m128i sh1 = _mm_srl_epi64(vU01, _mm_cvtsi32_si128(pCq[1].Shift));
			const __m128i sc01 = _mm_sub_epi64(_mm_unpacklo_epi64(sh0, _mm_unpackhi_epi64(sh1, sh1)), ss01);

			const __m128i d23 = _mm_shuffle_epi32(dots4, _MM_SHUFFLE(3, 3, 2, 2));
			const __m128i m23 = _mm_unpacklo_epi64(_mm_cvtsi32_si128(pCq[2].Mul), _mm_cvtsi32_si128(pCq[3].Mul));
			const __m128i p23 = _mm_sub_epi64(_mm_mul_epu32(d23, m23), _mm_slli_epi64(_mm_and_si128(_mm_srai_epi32(d23, 31), m23), 32));
			const __m128i r23 = _mm_unpacklo_epi64(
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[2].RoundAdd)),
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[3].RoundAdd)));
			const __m128i ss23 = _mm_unpacklo_epi64(
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[2].SignShift)),
				_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq[3].SignShift)));
			const __m128i vU23 = _mm_xor_si128(_mm_add_epi64(p23, r23), sign64);
			const __m128i sh2 = _mm_srl_epi64(vU23, _mm_cvtsi32_si128(pCq[2].Shift));
			const __m128i sh3 = _mm_srl_epi64(vU23, _mm_cvtsi32_si128(pCq[3].Shift));
			const __m128i sc23 = _mm_sub_epi64(_mm_unpacklo_epi64(sh2, _mm_unpackhi_epi64(sh3, sh3)), ss23);

			if constexpr (!OutputLogit && FastMode == 2)
			{
				const __m128i z01 = _mm_shuffle_epi32(sc01, _MM_SHUFFLE(2, 0, 2, 0));
				const __m128i z23 = _mm_shuffle_epi32(sc23, _MM_SHUFFLE(2, 0, 2, 0));
				const __m128i s4 = _mm_unpacklo_epi64(z01, z23);
				const __m128i b4 = _mm_set_epi32(pCq[3].BiasPlus32_32, pCq[2].BiasPlus32_32, pCq[1].BiasPlus32_32, pCq[0].BiasPlus32_32);
				const __m128i y4 = _mm_srai_epi32(_mm_add_epi32(s4, b4), 6);
				const __m128i y16 = _mm_packs_epi32(y4, y4);
				const __m128i clamped = _mm_max_epi16(_mm_set1_epi16(Phv2ActMin), _mm_min_epi16(_mm_set1_epi16(Phv2ActMax), y16));
				_mm_storel_epi64(reinterpret_cast<__m128i*>(pOut), clamped);
			}
			else
			{
				const __m128i b01 = _mm_unpacklo_epi64(
					_mm_loadl_epi64(reinterpret_cast<const __m128i*>(OutputLogit ? &pCq[0].Bias64 : &pCq[0].BiasPlus32)),
					_mm_loadl_epi64(reinterpret_cast<const __m128i*>(OutputLogit ? &pCq[1].Bias64 : &pCq[1].BiasPlus32)));
				const __m128i b23 = _mm_unpacklo_epi64(
					_mm_loadl_epi64(reinterpret_cast<const __m128i*>(OutputLogit ? &pCq[2].Bias64 : &pCq[2].BiasPlus32)),
					_mm_loadl_epi64(reinterpret_cast<const __m128i*>(OutputLogit ? &pCq[3].Bias64 : &pCq[3].BiasPlus32)));
				const __m128i q01 = _mm_add_epi64(sc01, b01);
				const __m128i q23 = _mm_add_epi64(sc23, b23);

				if constexpr (OutputLogit)
				{
					int64_t l01[2];
					int64_t l23[2];
					_mm_storeu_si128(reinterpret_cast<__m128i*>(l01), q01);
					_mm_storeu_si128(reinterpret_cast<__m128i*>(l23), q23);
					pOut[0] = Phv2SatI32(l01[0]);
					pOut[1] = Phv2SatI32(l01[1]);
					pOut[2] = Phv2SatI32(l23[0]);
					pOut[3] = Phv2SatI32(l23[1]);
				}
				else
				{
					const __m128i signShr6 = _mm_set_epi32(0x02000000, 0, 0x02000000, 0);
					const __m128i y01 = _mm_sub_epi64(_mm_srli_epi64(_mm_xor_si128(q01, sign64), 6), signShr6);
					const __m128i y23 = _mm_sub_epi64(_mm_srli_epi64(_mm_xor_si128(q23, sign64), 6), signShr6);

					if constexpr (FastMode >= 1)
					{
						const __m128i z01 = _mm_shuffle_epi32(y01, _MM_SHUFFLE(2, 0, 2, 0));
						const __m128i z23 = _mm_shuffle_epi32(y23, _MM_SHUFFLE(2, 0, 2, 0));
						const __m128i y4_32 = _mm_unpacklo_epi64(z01, z23);
						const __m128i y16 = _mm_packs_epi32(y4_32, y4_32);
						const __m128i clamped = _mm_max_epi16(_mm_set1_epi16(Phv2ActMin), _mm_min_epi16(_mm_set1_epi16(Phv2ActMax), y16));
						_mm_storel_epi64(reinterpret_cast<__m128i*>(pOut), clamped);
					}
					else
					{
						int64_t l01[2];
						int64_t l23[2];
						_mm_storeu_si128(reinterpret_cast<__m128i*>(l01), y01);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(l23), y23);
						pOut[0] = Phv2ClampAct(l01[0]);
						pOut[1] = Phv2ClampAct(l01[1]);
						pOut[2] = Phv2ClampAct(l23[0]);
						pOut[3] = Phv2ClampAct(l23[1]);
					}
				}
			}
		}

		template <bool OutputLogit, int FastMode, typename OutT>
		__forceinline void RequantPairSameChannelSSE2(
			__m128i acc0, __m128i acc1,
			const Phv2ChannelQuant* pCq,
			OutT& out0, OutT& out1) noexcept
		{
			__m128i s0 = _mm_add_epi32(acc0, _mm_shuffle_epi32(acc0, _MM_SHUFFLE(1, 0, 3, 2)));
			__m128i s1 = _mm_add_epi32(acc1, _mm_shuffle_epi32(acc1, _MM_SHUFFLE(1, 0, 3, 2)));
			s0 = _mm_add_epi32(s0, _mm_shuffle_epi32(s0, _MM_SHUFFLE(2, 3, 0, 1)));
			s1 = _mm_add_epi32(s1, _mm_shuffle_epi32(s1, _MM_SHUFFLE(2, 3, 0, 1)));
			const __m128i dots = _mm_unpacklo_epi64(s0, s1);

			const __m128i mLo = _mm_cvtsi32_si128(pCq->Mul);
			const __m128i mulv = _mm_unpacklo_epi64(mLo, mLo);
			const __m128i pU = _mm_mul_epu32(dots, mulv);
			const __m128i negCorr = _mm_slli_epi64(_mm_and_si128(_mm_srai_epi32(dots, 31), mulv), 32);
			const __m128i prod = _mm_sub_epi64(pU, negCorr);

			const __m128i sign64 = _mm_set_epi32(static_cast<int32_t>(0x80000000u), 0, static_cast<int32_t>(0x80000000u), 0);
			const __m128i rAddLo = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq->RoundAdd));
			const __m128i rAdd = _mm_unpacklo_epi64(rAddLo, rAddLo);
			const __m128i sShLo = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq->SignShift));
			const __m128i sSh = _mm_unpacklo_epi64(sShLo, sShLo);
			const __m128i shCnt = _mm_cvtsi32_si128(pCq->Shift);
			const __m128i scaled = _mm_sub_epi64(_mm_srl_epi64(_mm_xor_si128(_mm_add_epi64(prod, rAdd), sign64), shCnt), sSh);

			if constexpr (!OutputLogit && FastMode == 2)
			{
				const __m128i s32 = _mm_shuffle_epi32(scaled, _MM_SHUFFLE(2, 0, 2, 0));
				const __m128i y32 = _mm_srai_epi32(_mm_add_epi32(s32, _mm_set1_epi32(pCq->BiasPlus32_32)), 6);
				const __m128i y16 = _mm_packs_epi32(y32, y32);
				const __m128i clamped = _mm_max_epi16(_mm_set1_epi16(Phv2ActMin), _mm_min_epi16(_mm_set1_epi16(Phv2ActMax), y16));
				const uint32_t pair = static_cast<uint32_t>(_mm_cvtsi128_si32(clamped));
				out0 = static_cast<int16_t>(pair & 0xFFFFu);
				out1 = static_cast<int16_t>(pair >> 16);
			}
			else
			{
				const __m128i bLo = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(OutputLogit ? &pCq->Bias64 : &pCq->BiasPlus32));
				const __m128i q16 = _mm_add_epi64(scaled, _mm_unpacklo_epi64(bLo, bLo));

				if constexpr (OutputLogit)
				{
					int64_t lanes[2];
					_mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), q16);
					out0 = Phv2SatI32(lanes[0]);
					out1 = Phv2SatI32(lanes[1]);
				}
				else
				{
					const __m128i signShr6 = _mm_set_epi32(0x02000000, 0, 0x02000000, 0);
					const __m128i y64 = _mm_sub_epi64(_mm_srli_epi64(_mm_xor_si128(q16, sign64), 6), signShr6);

					if constexpr (FastMode >= 1)
					{
						const __m128i y32 = _mm_shuffle_epi32(y64, _MM_SHUFFLE(2, 0, 2, 0));
						const __m128i y16 = _mm_packs_epi32(y32, y32);
						const __m128i clamped = _mm_max_epi16(_mm_set1_epi16(Phv2ActMin), _mm_min_epi16(_mm_set1_epi16(Phv2ActMax), y16));
						const uint32_t pair = static_cast<uint32_t>(_mm_cvtsi128_si32(clamped));
						out0 = static_cast<int16_t>(pair & 0xFFFFu);
						out1 = static_cast<int16_t>(pair >> 16);
					}
					else
					{
						int64_t lanes[2];
						_mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), y64);
						out0 = Phv2ClampAct(lanes[0]);
						out1 = Phv2ClampAct(lanes[1]);
					}
				}
			}
		}

		template <bool OutputLogit, int FastMode, typename OutT>
		__forceinline OutT RequantSingleSSE2(__m128i acc, const Phv2ChannelQuant* pCq) noexcept
		{
			__m128i s = _mm_add_epi32(acc, _mm_shuffle_epi32(acc, _MM_SHUFFLE(1, 0, 3, 2)));
			s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(2, 3, 0, 1)));
			const __m128i mulv = _mm_cvtsi32_si128(pCq->Mul);
			const __m128i pU = _mm_mul_epu32(s, mulv);
			const __m128i negCorr = _mm_slli_epi64(_mm_and_si128(_mm_srai_epi32(s, 31), mulv), 32);
			const __m128i prod = _mm_sub_epi64(pU, negCorr);

			const __m128i sign64 = _mm_set_epi32(0, 0, static_cast<int32_t>(0x80000000u), 0);
			const __m128i rAdd = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq->RoundAdd));
			const __m128i sSh = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&pCq->SignShift));
			const __m128i shCnt = _mm_cvtsi32_si128(pCq->Shift);
			const __m128i scaled = _mm_sub_epi64(_mm_srl_epi64(_mm_xor_si128(_mm_add_epi64(prod, rAdd), sign64), shCnt), sSh);

			if constexpr (!OutputLogit && FastMode == 2)
			{
				const int32_t y32 = (_mm_cvtsi128_si32(scaled) + pCq->BiasPlus32_32) >> 6;
				return ClampAct32(y32);
			}
			else
			{
				const __m128i q16 = _mm_add_epi64(scaled, _mm_loadl_epi64(reinterpret_cast<const __m128i*>(OutputLogit ? &pCq->Bias64 : &pCq->BiasPlus32)));

				if constexpr (OutputLogit)
				{
					int64_t v = 0;
					_mm_storel_epi64(reinterpret_cast<__m128i*>(&v), q16);
					return Phv2SatI32(v);
				}
				else
				{
					const __m128i signShr6 = _mm_set_epi32(0, 0, 0x02000000, 0);
					const __m128i y64 = _mm_sub_epi64(_mm_srli_epi64(_mm_xor_si128(q16, sign64), 6), signShr6);

					if constexpr (FastMode >= 1)
					{
						const __m128i y16 = _mm_packs_epi32(y64, y64);
						const __m128i clamped = _mm_max_epi16(_mm_set1_epi16(Phv2ActMin), _mm_min_epi16(_mm_set1_epi16(Phv2ActMax), y16));
						return static_cast<int16_t>(_mm_cvtsi128_si32(clamped));
					}
					else
					{
						int64_t v = 0;
						_mm_storel_epi64(reinterpret_cast<__m128i*>(&v), y64);
						return Phv2ClampAct(v);
					}
				}
			}
		}

		bool CheckActBounds(const int16_t* pData, size_t count) noexcept
		{
			const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
			const __m128i vmax = _mm_set1_epi16(Phv2ActMax);
			__m128i bad = _mm_setzero_si128();
			size_t i = 0u;

			for (; i + 8u <= count; i += 8u)
			{
				const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pData + i));
				bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpgt_epi16(v, vmax), _mm_cmpgt_epi16(vmin, v)));
			}

			if (_mm_movemask_epi8(bad) != 0)
				return false;

#pragma loop(no_vector)
			for (; i < count; ++i)
			{
				if (pData[i] < Phv2ActMin || pData[i] > Phv2ActMax)
					return false;
			}

			return true;
		}

		Phv2Refusal ReadI16Tensor(ByteReader& reader, size_t count, std::vector<int16_t>& out, size_t& paramCounter) noexcept
		{
			const uint8_t* p = reader.Take(count * 2u);

			if (!p)
				return Phv2Refusal::TruncatedOrExtra;

			out.resize(count);

#pragma loop(no_vector)
			for (size_t i = 0u; i < count; ++i)
			{
				const int16_t v = ReadI16(p + i * 2u);

				if (v < Phv2ActMin || v > Phv2ActMax)
					return Phv2Refusal::WeightBounds;

				out[i] = v;
			}

			paramCounter += count;
			return Phv2Refusal::None;
		}

		Phv2Refusal ReadI32Tensor(ByteReader& reader, size_t count, int32_t limit, std::vector<int32_t>& out, size_t& paramCounter) noexcept
		{
			const uint8_t* p = reader.Take(count * 4u);

			if (!p)
				return Phv2Refusal::TruncatedOrExtra;

			out.resize(count);

#pragma loop(no_vector)
			for (size_t i = 0u; i < count; ++i)
			{
				const int32_t v = ReadI32(p + i * 4u);

				if (v < -limit || v > limit)
					return Phv2Refusal::WeightBounds;

				out[i] = v;
			}

			paramCounter += count;
			return Phv2Refusal::None;
		}

		Phv2Refusal ReadQLinear(ByteReader& reader, int32_t inFeatures, int32_t outFeatures, Phv2QLinearLayer& layer, size_t& paramCounter) noexcept
		{
			const size_t wCount = static_cast<size_t>(outFeatures) * static_cast<size_t>(inFeatures);
			const size_t oCount = static_cast<size_t>(outFeatures);
			const uint8_t* pW = reader.Take(wCount);
			const uint8_t* pMul = reader.Take(oCount * 4u);
			const uint8_t* pShift = reader.Take(oCount);
			const uint8_t* pBias = reader.Take(oCount * 4u);

			if (!pW || !pMul || !pShift || !pBias)
				return Phv2Refusal::TruncatedOrExtra;

			layer.InFeatures = inFeatures;
			layer.OutFeatures = outFeatures;
			layer.Weight.resize(wCount);
			layer.Mul.resize(oCount);
			layer.Shift.resize(oCount);
			layer.Bias.resize(oCount);
			layer.ChQuant.resize(oCount);
			bool allFastClamp = true;
			bool allFastI32 = true;
			const int64_t maxAbsDot = static_cast<int64_t>(inFeatures) * 127LL * 16383LL;

#pragma loop(no_vector)
			for (size_t i = 0u; i < wCount; ++i)
			{
				const int8_t w = static_cast<int8_t>(pW[i]);

				if (w == -128)
					return Phv2Refusal::WeightBounds;

				layer.Weight[i] = w;
			}

#pragma loop(no_vector)
			for (size_t o = 0u; o < oCount; ++o)
			{
				const int32_t m = ReadI32(pMul + o * 4u);
				const uint8_t sh = pShift[o];
				const int32_t b = ReadI32(pBias + o * 4u);

				if (m < 0 || m > Phv2MulMax || sh > Phv2ShiftMax || b < -Phv2BiasMax || b > Phv2BiasMax)
					return Phv2Refusal::WeightBounds;

				layer.Mul[o] = m;
				layer.Shift[o] = sh;
				layer.Bias[o] = b;
				const int64_t rAdd = (sh == 0u) ? 0LL : (1LL << (sh - 1u));
				Phv2ChannelQuant& cq = layer.ChQuant[o];
				cq.Mul = m;
				cq.Shift = static_cast<int32_t>(sh);
				cq.BiasPlus32_32 = b + 32;
				cq.Pad = 0;
				cq.RoundAdd = rAdd;
				cq.SignShift = (1ULL << 63) >> sh;
				cq.Bias64 = static_cast<int64_t>(b);
				cq.BiasPlus32 = static_cast<int64_t>(b) + 32LL;

				if (m != 0 && sh < 26u)
					allFastClamp = false;

				const int64_t maxProd = maxAbsDot * static_cast<int64_t>(m);
				const int64_t maxScaled = (sh == 0u) ? maxProd : ((maxProd + rAdd) >> sh);
				const int64_t absB = (b < 0) ? -static_cast<int64_t>(b) : static_cast<int64_t>(b);

				if (maxScaled > 2147483000LL || (maxScaled + absB + 64LL) > 2147483647LL)
					allFastI32 = false;
			}

			layer.FastClampSafe = allFastClamp;
			layer.FastI32Safe = allFastI32;
			paramCounter += wCount + oCount;
			return Phv2Refusal::None;
		}

		void LinearActScalar(const Phv2QLinearLayer& layer, const int16_t* pX, int32_t nTokens, int16_t* pY) noexcept
		{
			const int32_t K = layer.InFeatures;
			const int32_t O = layer.OutFeatures;
			const int8_t* pW = layer.Weight.data();
			const int32_t* pMul = layer.Mul.data();
			const uint8_t* pSh = layer.Shift.data();
			const int32_t* pBias = layer.Bias.data();

			for (int32_t t = 0; t < nTokens; ++t)
			{
				const int16_t* pXt = pX + static_cast<size_t>(t) * static_cast<size_t>(K);
				int16_t* pYt = pY + static_cast<size_t>(t) * static_cast<size_t>(O);

				for (int32_t o = 0; o < O; ++o)
				{
					const int8_t* pWRow = pW + static_cast<size_t>(o) * static_cast<size_t>(K);
					int32_t dot = 0;

#pragma loop(no_vector)
					for (int32_t k = 0; k < K; ++k)
						dot += static_cast<int32_t>(pWRow[k]) * static_cast<int32_t>(pXt[k]);

					pYt[o] = RequantAct(dot, pMul[o], pSh[o], pBias[o]);
				}
			}
		}

		void LinearLogitScalar(const Phv2QLinearLayer& layer, const int16_t* pX, int32_t nTokens, int32_t* pY) noexcept
		{
			const int32_t K = layer.InFeatures;
			const int32_t O = layer.OutFeatures;
			const int8_t* pW = layer.Weight.data();
			const int32_t* pMul = layer.Mul.data();
			const uint8_t* pSh = layer.Shift.data();
			const int32_t* pBias = layer.Bias.data();

			for (int32_t t = 0; t < nTokens; ++t)
			{
				const int16_t* pXt = pX + static_cast<size_t>(t) * static_cast<size_t>(K);
				int32_t* pYt = pY + static_cast<size_t>(t) * static_cast<size_t>(O);

				for (int32_t o = 0; o < O; ++o)
				{
					const int8_t* pWRow = pW + static_cast<size_t>(o) * static_cast<size_t>(K);
					int32_t dot = 0;

#pragma loop(no_vector)
					for (int32_t k = 0; k < K; ++k)
						dot += static_cast<int32_t>(pWRow[k]) * static_cast<int32_t>(pXt[k]);

					pYt[o] = RequantLogit(dot, pMul[o], pSh[o], pBias[o]);
				}
			}
		}

		template <bool AlignedK16>
		__forceinline void PackQuadTokensSSE2(
			int16_t* pXPack,
			const int16_t* pX0, const int16_t* pX1, const int16_t* pX2, const int16_t* pX3,
			int32_t kVec16End, bool hasVec8) noexcept
		{
			int16_t* pDst = pXPack;

			for (int32_t k = 0; k < kVec16End; k += 16)
			{
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 0),  _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX0 + k)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 8),  _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX1 + k)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 16), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX2 + k)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 24), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX3 + k)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 32), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX0 + k + 8)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 40), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX1 + k + 8)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 48), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX2 + k + 8)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 56), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX3 + k + 8)));
				pDst += 64;
			}

			if constexpr (!AlignedK16)
			{
				if (hasVec8)
				{
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 0),  _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX0 + kVec16End)));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 8),  _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX1 + kVec16End)));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 16), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX2 + kVec16End)));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + 24), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pX3 + kVec16End)));
				}
			}
		}

		template <bool OutputLogit, bool AlignedK16, int FastMode, typename OutT>
		void RunPackedQuadLayerSSE2(
			const Phv2QLinearLayer& layer,
			const int16_t* pXPack,
			const int16_t* pX0, const int16_t* pX1, const int16_t* pX2, const int16_t* pX3,
			OutT* pY0, OutT* pY1, OutT* pY2, OutT* pY3) noexcept
		{
			const int32_t K = layer.InFeatures;
			const int32_t O = layer.OutFeatures;
			const int8_t* pW = layer.Weight.data();
			const Phv2ChannelQuant* pCq = layer.ChQuant.data();
			const int32_t nVec16 = K >> 4;
			const int32_t kVec16End = nVec16 << 4;
			const bool hasVec8 = !AlignedK16 && ((K - kVec16End) >= 8);
			const int32_t kTailStart = hasVec8 ? (kVec16End + 8) : kVec16End;

			for (int32_t o = 0; o < O; ++o)
			{
				const int8_t* pWCur = pW + static_cast<size_t>(o) * static_cast<size_t>(K);
				const int16_t* pXCur = pXPack;
				__m128i acc0 = _mm_setzero_si128();
				__m128i acc1 = _mm_setzero_si128();
				__m128i acc2 = _mm_setzero_si128();
				__m128i acc3 = _mm_setzero_si128();

				for (int32_t n = nVec16; n > 0; --n)
				{
					const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pWCur));

					const __m128i wlo = _mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8);
					acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 0)), wlo));
					acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 8)), wlo));
					acc2 = _mm_add_epi32(acc2, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 16)), wlo));
					acc3 = _mm_add_epi32(acc3, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 24)), wlo));

					const __m128i whi = _mm_srai_epi16(_mm_unpackhi_epi8(w8, w8), 8);
					acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 32)), whi));
					acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 40)), whi));
					acc2 = _mm_add_epi32(acc2, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 48)), whi));
					acc3 = _mm_add_epi32(acc3, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 56)), whi));

					pWCur += 16;
					pXCur += 64;
				}

				if constexpr (!AlignedK16)
				{
					if (hasVec8)
					{
						const __m128i w8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(pWCur));
						const __m128i wlo = _mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8);
						acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 0)), wlo));
						acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 8)), wlo));
						acc2 = _mm_add_epi32(acc2, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 16)), wlo));
						acc3 = _mm_add_epi32(acc3, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 24)), wlo));
					}

					int32_t tail0 = 0;
					int32_t tail1 = 0;
					int32_t tail2 = 0;
					int32_t tail3 = 0;
					const int8_t* pWRow = pW + static_cast<size_t>(o) * static_cast<size_t>(K);

#pragma loop(no_vector)
					for (int32_t k = kTailStart; k < K; ++k)
					{
						const int32_t wv = static_cast<int32_t>(pWRow[k]);
						tail0 += wv * static_cast<int32_t>(pX0[k]);
						tail1 += wv * static_cast<int32_t>(pX1[k]);
						tail2 += wv * static_cast<int32_t>(pX2[k]);
						tail3 += wv * static_cast<int32_t>(pX3[k]);
					}

					acc0 = _mm_add_epi32(acc0, _mm_cvtsi32_si128(tail0));
					acc1 = _mm_add_epi32(acc1, _mm_cvtsi32_si128(tail1));
					acc2 = _mm_add_epi32(acc2, _mm_cvtsi32_si128(tail2));
					acc3 = _mm_add_epi32(acc3, _mm_cvtsi32_si128(tail3));
				}

				OutT dummyOut = 0;
				RequantQuadSameChannelSSE2<OutputLogit, FastMode>(
					acc0, acc1, acc2, acc3, pCq + o,
					pY0[o], pY1[o], pY2[o], pY3 ? pY3[o] : dummyOut);
			}
		}

		template <bool OutputLogit, bool AlignedK16, int FastMode, typename OutT>
		void LinearSSE2Remainder(const Phv2QLinearLayer& layer, const int16_t* pX, int32_t startT, int32_t nTokens, OutT* pY) noexcept
		{
			const int32_t K = layer.InFeatures;
			const int32_t O = layer.OutFeatures;
			const int8_t* pW = layer.Weight.data();
			const Phv2ChannelQuant* pCq = layer.ChQuant.data();
			const int32_t nVec16 = K >> 4;
			const int32_t kVec16End = nVec16 << 4;
			const bool hasVec8 = !AlignedK16 && ((K - kVec16End) >= 8);
			const int32_t kTailStart = hasVec8 ? (kVec16End + 8) : kVec16End;

			int32_t t = startT;

			for (; t + 2 <= nTokens; t += 2)
			{
				const int16_t* pX0Base = pX + static_cast<size_t>(t + 0) * static_cast<size_t>(K);
				const int16_t* pX1Base = pX + static_cast<size_t>(t + 1) * static_cast<size_t>(K);
				OutT* pY0 = pY + static_cast<size_t>(t + 0) * static_cast<size_t>(O);
				OutT* pY1 = pY + static_cast<size_t>(t + 1) * static_cast<size_t>(O);

				for (int32_t o = 0; o < O; ++o)
				{
					const int8_t* pWCur = pW + static_cast<size_t>(o) * static_cast<size_t>(K);
					const int16_t* pX0Cur = pX0Base;
					const int16_t* pX1Cur = pX1Base;
					__m128i acc0 = _mm_setzero_si128();
					__m128i acc1 = _mm_setzero_si128();

					for (int32_t n = nVec16; n > 0; --n)
					{
						const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pWCur));
						const __m128i wlo = _mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8);
						const __m128i whi = _mm_srai_epi16(_mm_unpackhi_epi8(w8, w8), 8);

						acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pX0Cur)), wlo));
						acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pX1Cur)), wlo));
						acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pX0Cur + 8)), whi));
						acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pX1Cur + 8)), whi));

						pWCur += 16;
						pX0Cur += 16;
						pX1Cur += 16;
					}

					if constexpr (!AlignedK16)
					{
						if (hasVec8)
						{
							const __m128i w8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(pWCur));
							const __m128i wlo = _mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8);
							acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pX0Cur)), wlo));
							acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pX1Cur)), wlo));
						}

						int32_t tail0 = 0;
						int32_t tail1 = 0;
						const int8_t* pWRow = pW + static_cast<size_t>(o) * static_cast<size_t>(K);

#pragma loop(no_vector)
						for (int32_t k = kTailStart; k < K; ++k)
						{
							const int32_t wv = static_cast<int32_t>(pWRow[k]);
							tail0 += wv * static_cast<int32_t>(pX0Base[k]);
							tail1 += wv * static_cast<int32_t>(pX1Base[k]);
						}

						acc0 = _mm_add_epi32(acc0, _mm_cvtsi32_si128(tail0));
						acc1 = _mm_add_epi32(acc1, _mm_cvtsi32_si128(tail1));
					}

					RequantPairSameChannelSSE2<OutputLogit, FastMode>(acc0, acc1, pCq + o, pY0[o], pY1[o]);
				}
			}

			for (; t < nTokens; ++t)
			{
				const int16_t* pXBase = pX + static_cast<size_t>(t) * static_cast<size_t>(K);
				OutT* pYt = pY + static_cast<size_t>(t) * static_cast<size_t>(O);

				int32_t o = 0;

				for (; o + 4 <= O; o += 4)
				{
					const int8_t* pW0Cur = pW + static_cast<size_t>(o + 0) * static_cast<size_t>(K);
					const int8_t* pW2Cur = pW + static_cast<size_t>(o + 2) * static_cast<size_t>(K);
					const int16_t* pXCur = pXBase;

					__m128i acc0 = _mm_setzero_si128();
					__m128i acc1 = _mm_setzero_si128();
					__m128i acc2 = _mm_setzero_si128();
					__m128i acc3 = _mm_setzero_si128();

					for (int32_t n = nVec16; n > 0; --n)
					{
						{
							const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pW0Cur));
							acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur))));
							acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_srai_epi16(_mm_unpackhi_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 8))));
						}
						{
							const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pW0Cur + K));
							acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur))));
							acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_srai_epi16(_mm_unpackhi_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 8))));
						}
						{
							const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pW2Cur));
							acc2 = _mm_add_epi32(acc2, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur))));
							acc2 = _mm_add_epi32(acc2, _mm_madd_epi16(_mm_srai_epi16(_mm_unpackhi_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 8))));
						}
						{
							const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pW2Cur + K));
							acc3 = _mm_add_epi32(acc3, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur))));
							acc3 = _mm_add_epi32(acc3, _mm_madd_epi16(_mm_srai_epi16(_mm_unpackhi_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 8))));
						}

						pW0Cur += 16;
						pW2Cur += 16;
						pXCur += 16;
					}

					if constexpr (!AlignedK16)
					{
						if (hasVec8)
						{
							const __m128i xlo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur));
							const __m128i w8_0 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(pW0Cur));
							const __m128i w8_1 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(pW0Cur + K));
							const __m128i w8_2 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(pW2Cur));
							const __m128i w8_3 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(pW2Cur + K));
							acc0 = _mm_add_epi32(acc0, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8_0, w8_0), 8), xlo));
							acc1 = _mm_add_epi32(acc1, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8_1, w8_1), 8), xlo));
							acc2 = _mm_add_epi32(acc2, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8_2, w8_2), 8), xlo));
							acc3 = _mm_add_epi32(acc3, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8_3, w8_3), 8), xlo));
						}

						int32_t tail0 = 0;
						int32_t tail1 = 0;
						int32_t tail2 = 0;
						int32_t tail3 = 0;
						const int8_t* pW0 = pW + static_cast<size_t>(o + 0) * static_cast<size_t>(K);
						const int8_t* pW1 = pW0 + K;
						const int8_t* pW2 = pW1 + K;
						const int8_t* pW3 = pW2 + K;

#pragma loop(no_vector)
						for (int32_t k = kTailStart; k < K; ++k)
						{
							const int32_t xv = static_cast<int32_t>(pXBase[k]);
							tail0 += static_cast<int32_t>(pW0[k]) * xv;
							tail1 += static_cast<int32_t>(pW1[k]) * xv;
							tail2 += static_cast<int32_t>(pW2[k]) * xv;
							tail3 += static_cast<int32_t>(pW3[k]) * xv;
						}

						acc0 = _mm_add_epi32(acc0, _mm_cvtsi32_si128(tail0));
						acc1 = _mm_add_epi32(acc1, _mm_cvtsi32_si128(tail1));
						acc2 = _mm_add_epi32(acc2, _mm_cvtsi32_si128(tail2));
						acc3 = _mm_add_epi32(acc3, _mm_cvtsi32_si128(tail3));
					}

					RequantQuadDiffChannelSSE2<OutputLogit, FastMode>(acc0, acc1, acc2, acc3, pCq + o, pYt + o);
				}

				for (; o < O; ++o)
				{
					const int8_t* pWCur = pW + static_cast<size_t>(o) * static_cast<size_t>(K);
					const int16_t* pXCur = pXBase;
					__m128i acc = _mm_setzero_si128();

					for (int32_t n = nVec16; n > 0; --n)
					{
						const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pWCur));
						acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur))));
						acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_srai_epi16(_mm_unpackhi_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur + 8))));
						pWCur += 16;
						pXCur += 16;
					}

					if constexpr (!AlignedK16)
					{
						if (hasVec8)
						{
							const __m128i w8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(pWCur));
							acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(w8, w8), 8), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXCur))));
						}

						int32_t tail = 0;
						const int8_t* pWRow = pW + static_cast<size_t>(o) * static_cast<size_t>(K);

#pragma loop(no_vector)
						for (int32_t k = kTailStart; k < K; ++k)
							tail += static_cast<int32_t>(pWRow[k]) * static_cast<int32_t>(pXBase[k]);

						acc = _mm_add_epi32(acc, _mm_cvtsi32_si128(tail));
					}

					pYt[o] = RequantSingleSSE2<OutputLogit, FastMode, OutT>(acc, pCq + o);
				}
			}
		}

		template <bool OutputLogit, bool AlignedK16, int FastMode, typename OutT>
		void LinearSSE2Core(const Phv2QLinearLayer& layer, const int16_t* pX, int32_t nTokens, OutT* pY) noexcept
		{
			const int32_t K = layer.InFeatures;
			const int32_t O = layer.OutFeatures;
			const int32_t kVec16End = (K >> 4) << 4;
			const bool hasVec8 = !AlignedK16 && ((K - kVec16End) >= 8);

			int32_t t = 0;

			if (nTokens >= 3)
			{
				alignas(16) int16_t xPack[4 * Phv2MaxInputDim];

				for (; t + 3 <= nTokens; )
				{
					const bool full4 = (t + 4 <= nTokens);
					const int16_t* pX0 = pX + static_cast<size_t>(t + 0) * static_cast<size_t>(K);
					const int16_t* pX1 = pX + static_cast<size_t>(t + 1) * static_cast<size_t>(K);
					const int16_t* pX2 = pX + static_cast<size_t>(t + 2) * static_cast<size_t>(K);
					const int16_t* pX3 = full4 ? (pX + static_cast<size_t>(t + 3) * static_cast<size_t>(K)) : pX2;

					PackQuadTokensSSE2<AlignedK16>(xPack, pX0, pX1, pX2, pX3, kVec16End, hasVec8);

					OutT* pY0 = pY + static_cast<size_t>(t + 0) * static_cast<size_t>(O);
					OutT* pY1 = pY + static_cast<size_t>(t + 1) * static_cast<size_t>(O);
					OutT* pY2 = pY + static_cast<size_t>(t + 2) * static_cast<size_t>(O);
					OutT* pY3 = full4 ? (pY + static_cast<size_t>(t + 3) * static_cast<size_t>(O)) : nullptr;

					RunPackedQuadLayerSSE2<OutputLogit, AlignedK16, FastMode>(
						layer, xPack, pX0, pX1, pX2, pX3, pY0, pY1, pY2, pY3);
					t += full4 ? 4 : 3;
				}
			}

			if (t < nTokens)
				LinearSSE2Remainder<OutputLogit, AlignedK16, FastMode>(layer, pX, t, nTokens, pY);
		}

		template <int FastMode>
		void LinearAct2AlignedSSE2(
			const Phv2QLinearLayer& layerA, const Phv2QLinearLayer& layerB,
			const int16_t* pX, int32_t nTokens,
			int16_t* pYA, int16_t* pYB) noexcept
		{
			const int32_t K = layerA.InFeatures;
			const int32_t OA = layerA.OutFeatures;
			const int32_t OB = layerB.OutFeatures;
			int32_t t = 0;

			if (nTokens >= 3)
			{
				alignas(16) int16_t xPack[4 * Phv2MaxInputDim];

				for (; t + 3 <= nTokens; )
				{
					const bool full4 = (t + 4 <= nTokens);
					const int16_t* pX0 = pX + static_cast<size_t>(t + 0) * static_cast<size_t>(K);
					const int16_t* pX1 = pX + static_cast<size_t>(t + 1) * static_cast<size_t>(K);
					const int16_t* pX2 = pX + static_cast<size_t>(t + 2) * static_cast<size_t>(K);
					const int16_t* pX3 = full4 ? (pX + static_cast<size_t>(t + 3) * static_cast<size_t>(K)) : pX2;

					PackQuadTokensSSE2<true>(xPack, pX0, pX1, pX2, pX3, K, false);

					RunPackedQuadLayerSSE2<false, true, FastMode>(
						layerA, xPack, pX0, pX1, pX2, pX3,
						pYA + static_cast<size_t>(t + 0) * OA,
						pYA + static_cast<size_t>(t + 1) * OA,
						pYA + static_cast<size_t>(t + 2) * OA,
						full4 ? (pYA + static_cast<size_t>(t + 3) * OA) : nullptr);

					RunPackedQuadLayerSSE2<false, true, FastMode>(
						layerB, xPack, pX0, pX1, pX2, pX3,
						pYB + static_cast<size_t>(t + 0) * OB,
						pYB + static_cast<size_t>(t + 1) * OB,
						pYB + static_cast<size_t>(t + 2) * OB,
						full4 ? (pYB + static_cast<size_t>(t + 3) * OB) : nullptr);

					t += full4 ? 4 : 3;
				}
			}

			if (t < nTokens)
			{
				LinearSSE2Remainder<false, true, FastMode>(layerA, pX, t, nTokens, pYA);
				LinearSSE2Remainder<false, true, FastMode>(layerB, pX, t, nTokens, pYB);
			}
		}

		template <int FastMode>
		void LinearAct3AlignedSSE2(
			const Phv2QLinearLayer& layerA, const Phv2QLinearLayer& layerB, const Phv2QLinearLayer& layerC,
			const int16_t* pX, int32_t nTokens,
			int16_t* pYA, int16_t* pYB, int16_t* pYC) noexcept
		{
			const int32_t K = layerA.InFeatures;
			const int32_t OA = layerA.OutFeatures;
			const int32_t OB = layerB.OutFeatures;
			const int32_t OC = layerC.OutFeatures;
			int32_t t = 0;

			if (nTokens >= 3)
			{
				alignas(16) int16_t xPack[4 * Phv2MaxInputDim];

				for (; t + 3 <= nTokens; )
				{
					const bool full4 = (t + 4 <= nTokens);
					const int16_t* pX0 = pX + static_cast<size_t>(t + 0) * static_cast<size_t>(K);
					const int16_t* pX1 = pX + static_cast<size_t>(t + 1) * static_cast<size_t>(K);
					const int16_t* pX2 = pX + static_cast<size_t>(t + 2) * static_cast<size_t>(K);
					const int16_t* pX3 = full4 ? (pX + static_cast<size_t>(t + 3) * static_cast<size_t>(K)) : pX2;

					PackQuadTokensSSE2<true>(xPack, pX0, pX1, pX2, pX3, K, false);

					RunPackedQuadLayerSSE2<false, true, FastMode>(
						layerA, xPack, pX0, pX1, pX2, pX3,
						pYA + static_cast<size_t>(t + 0) * OA,
						pYA + static_cast<size_t>(t + 1) * OA,
						pYA + static_cast<size_t>(t + 2) * OA,
						full4 ? (pYA + static_cast<size_t>(t + 3) * OA) : nullptr);

					RunPackedQuadLayerSSE2<false, true, FastMode>(
						layerB, xPack, pX0, pX1, pX2, pX3,
						pYB + static_cast<size_t>(t + 0) * OB,
						pYB + static_cast<size_t>(t + 1) * OB,
						pYB + static_cast<size_t>(t + 2) * OB,
						full4 ? (pYB + static_cast<size_t>(t + 3) * OB) : nullptr);

					RunPackedQuadLayerSSE2<false, true, FastMode>(
						layerC, xPack, pX0, pX1, pX2, pX3,
						pYC + static_cast<size_t>(t + 0) * OC,
						pYC + static_cast<size_t>(t + 1) * OC,
						pYC + static_cast<size_t>(t + 2) * OC,
						full4 ? (pYC + static_cast<size_t>(t + 3) * OC) : nullptr);

					t += full4 ? 4 : 3;
				}
			}

			if (t < nTokens)
			{
				LinearSSE2Remainder<false, true, FastMode>(layerA, pX, t, nTokens, pYA);
				LinearSSE2Remainder<false, true, FastMode>(layerB, pX, t, nTokens, pYB);
				LinearSSE2Remainder<false, true, FastMode>(layerC, pX, t, nTokens, pYC);
			}
		}

		template <bool OutputLogit, typename OutT>
		inline void LinearSSE2Impl(const Phv2QLinearLayer& layer, const int16_t* pX, int32_t nTokens, OutT* pY) noexcept
		{
			if ((layer.InFeatures & 15) == 0)
			{
				if constexpr (!OutputLogit)
				{
					if (layer.FastI32Safe)
					{
						LinearSSE2Core<OutputLogit, true, 2, OutT>(layer, pX, nTokens, pY);
						return;
					}
				}

				if (layer.FastClampSafe)
					LinearSSE2Core<OutputLogit, true, 1, OutT>(layer, pX, nTokens, pY);
				else
					LinearSSE2Core<OutputLogit, true, 0, OutT>(layer, pX, nTokens, pY);
			}
			else
			{
				if constexpr (!OutputLogit)
				{
					if (layer.FastI32Safe)
					{
						LinearSSE2Core<OutputLogit, false, 2, OutT>(layer, pX, nTokens, pY);
						return;
					}
				}

				if (layer.FastClampSafe)
					LinearSSE2Core<OutputLogit, false, 1, OutT>(layer, pX, nTokens, pY);
				else
					LinearSSE2Core<OutputLogit, false, 0, OutT>(layer, pX, nTokens, pY);
			}
		}

		inline void RunLinearAct(const Phv2QLinearLayer& layer, const int16_t* pX, int32_t nTokens, int16_t* pY, Phv2Backend backend) noexcept
		{
			if (backend == Phv2Backend::SSE2)
				LinearSSE2Impl<false, int16_t>(layer, pX, nTokens, pY);
			else
				LinearActScalar(layer, pX, nTokens, pY);
		}

		inline void RunLinearAct2(
			const Phv2QLinearLayer& layerA, const Phv2QLinearLayer& layerB,
			const int16_t* pX, int32_t nTokens,
			int16_t* pYA, int16_t* pYB, Phv2Backend backend) noexcept
		{
			if (backend == Phv2Backend::SSE2 && (layerA.InFeatures & 15) == 0 && layerA.InFeatures == layerB.InFeatures)
			{
				if (layerA.FastI32Safe && layerB.FastI32Safe)
					LinearAct2AlignedSSE2<2>(layerA, layerB, pX, nTokens, pYA, pYB);
				else if (layerA.FastClampSafe && layerB.FastClampSafe)
					LinearAct2AlignedSSE2<1>(layerA, layerB, pX, nTokens, pYA, pYB);
				else
					LinearAct2AlignedSSE2<0>(layerA, layerB, pX, nTokens, pYA, pYB);
			}
			else
			{
				RunLinearAct(layerA, pX, nTokens, pYA, backend);
				RunLinearAct(layerB, pX, nTokens, pYB, backend);
			}
		}

		inline void RunLinearAct3(
			const Phv2QLinearLayer& layerA, const Phv2QLinearLayer& layerB, const Phv2QLinearLayer& layerC,
			const int16_t* pX, int32_t nTokens,
			int16_t* pYA, int16_t* pYB, int16_t* pYC, Phv2Backend backend) noexcept
		{
			if (backend == Phv2Backend::SSE2 && (layerA.InFeatures & 15) == 0
				&& layerA.InFeatures == layerB.InFeatures && layerA.InFeatures == layerC.InFeatures)
			{
				if (layerA.FastI32Safe && layerB.FastI32Safe && layerC.FastI32Safe)
					LinearAct3AlignedSSE2<2>(layerA, layerB, layerC, pX, nTokens, pYA, pYB, pYC);
				else if (layerA.FastClampSafe && layerB.FastClampSafe && layerC.FastClampSafe)
					LinearAct3AlignedSSE2<1>(layerA, layerB, layerC, pX, nTokens, pYA, pYB, pYC);
				else
					LinearAct3AlignedSSE2<0>(layerA, layerB, layerC, pX, nTokens, pYA, pYB, pYC);
			}
			else
			{
				RunLinearAct(layerA, pX, nTokens, pYA, backend);
				RunLinearAct(layerB, pX, nTokens, pYB, backend);
				RunLinearAct(layerC, pX, nTokens, pYC, backend);
			}
		}

		inline void RunLinearLogit(const Phv2QLinearLayer& layer, const int16_t* pX, int32_t nTokens, int32_t* pY, Phv2Backend backend) noexcept
		{
			if (backend == Phv2Backend::SSE2)
				LinearSSE2Impl<true, int32_t>(layer, pX, nTokens, pY);
			else
				LinearLogitScalar(layer, pX, nTokens, pY);
		}

		void RmsNorm(const int16_t* pX, const int16_t* pGamma, int32_t nTokens, int32_t D, int16_t* pY, Phv2Backend backend) noexcept
		{
			const bool pow2D = (D & (D - 1)) == 0;
			int log2D = 0;

			if (pow2D)
			{
				for (int32_t tmp = D; tmp > 1; tmp >>= 1)
					++log2D;
			}

			for (int32_t t = 0; t < nTokens; ++t)
			{
				const int16_t* pXt = pX + static_cast<size_t>(t) * static_cast<size_t>(D);
				int16_t* pYt = pY + static_cast<size_t>(t) * static_cast<size_t>(D);

				uint64_t sumSq = 0ULL;

				if (backend == Phv2Backend::SSE2)
				{
					const __m128i zero = _mm_setzero_si128();
					__m128i sum64 = _mm_setzero_si128();

					for (int32_t j = 0; j < D; j += 8)
					{
						const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXt + j));
						const __m128i sq = _mm_madd_epi16(v, v);
						sum64 = _mm_add_epi64(sum64, _mm_unpacklo_epi32(sq, zero));
						sum64 = _mm_add_epi64(sum64, _mm_unpackhi_epi32(sq, zero));
					}

					uint64_t lanes[2];
					_mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), sum64);
					sumSq = lanes[0] + lanes[1];
				}
				else
				{
#pragma loop(no_vector)
					for (int32_t j = 0; j < D; ++j)
					{
						const int32_t v = static_cast<int32_t>(pXt[j]);
						sumSq += static_cast<uint64_t>(v * v);
					}
				}

				const uint64_t meanSqQ20 = (pow2D
					? ((sumSq + static_cast<uint64_t>(D >> 1)) >> log2D)
					: ((sumSq + static_cast<uint64_t>(D / 2)) / static_cast<uint64_t>(D))) + Phv2RmsEpsQ20;
				const uint32_t rmsQ20 = Phv2ISqrt64(meanSqQ20 << 20);
				const int32_t invRmsQ16 = static_cast<int32_t>(RoundDivideU64(1ULL << 36, static_cast<uint64_t>(rmsQ20)));

				if (backend == Phv2Backend::SSE2)
				{
					const __m128i invLo = _mm_cvtsi32_si128(invRmsQ16);
					const __m128i invV = _mm_unpacklo_epi64(invLo, invLo);
					const __m128i rAdd26 = _mm_set_epi32(0, 1 << 25, 0, 1 << 25);
					const __m128i sign64 = _mm_set_epi32(static_cast<int32_t>(0x80000000u), 0, static_cast<int32_t>(0x80000000u), 0);
					const __m128i signShr26 = _mm_set_epi32(0x00000020, 0, 0x00000020, 0);
					const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
					const __m128i vmax = _mm_set1_epi16(Phv2ActMax);

					for (int32_t j = 0; j < D; j += 8)
					{
						const __m128i vx = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pXt + j));
						const __m128i vg = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pGamma + j));
						const __m128i lo16 = _mm_mullo_epi16(vx, vg);
						const __m128i hi16 = _mm_mulhi_epi16(vx, vg);
						const __m128i xg03 = _mm_unpacklo_epi16(lo16, hi16);
						const __m128i xg47 = _mm_unpackhi_epi16(lo16, hi16);

						auto scalePair = [&](__m128i xgPair) noexcept -> __m128i
						{
							const __m128i pU = _mm_mul_epu32(xgPair, invV);
							const __m128i neg = _mm_slli_epi64(_mm_and_si128(_mm_srai_epi32(xgPair, 31), invV), 32);
							const __m128i prod = _mm_sub_epi64(pU, neg);
							const __m128i y64 = _mm_sub_epi64(_mm_srli_epi64(_mm_xor_si128(_mm_add_epi64(prod, rAdd26), sign64), 26), signShr26);
							return _mm_shuffle_epi32(y64, _MM_SHUFFLE(2, 0, 2, 0));
						};

						const __m128i y01 = scalePair(_mm_shuffle_epi32(xg03, _MM_SHUFFLE(1, 1, 0, 0)));
						const __m128i y23 = scalePair(_mm_shuffle_epi32(xg03, _MM_SHUFFLE(3, 3, 2, 2)));
						const __m128i y45 = scalePair(_mm_shuffle_epi32(xg47, _MM_SHUFFLE(1, 1, 0, 0)));
						const __m128i y67 = scalePair(_mm_shuffle_epi32(xg47, _MM_SHUFFLE(3, 3, 2, 2)));

						const __m128i y03 = _mm_unpacklo_epi64(y01, y23);
						const __m128i y47 = _mm_unpacklo_epi64(y45, y67);
						const __m128i packed = _mm_packs_epi32(y03, y47);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(pYt + j), _mm_max_epi16(vmin, _mm_min_epi16(vmax, packed)));
					}
				}
				else
				{
#pragma loop(no_vector)
					for (int32_t j = 0; j < D; ++j)
					{
						const int32_t xg = static_cast<int32_t>(pXt[j]) * static_cast<int32_t>(pGamma[j]);
						const int64_t prod = __emul(xg, invRmsQ16);
						const int32_t y32 = static_cast<int32_t>(((prod >> 25) + 1) >> 1);
						pYt[j] = ClampAct32(y32);
					}
				}
			}
		}

		void AddClampInplace(int16_t* pDst, const int16_t* pSrc, int32_t count, Phv2Backend backend) noexcept
		{
			if (backend == Phv2Backend::SSE2)
			{
				const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
				const __m128i vmax = _mm_set1_epi16(Phv2ActMax);
				int32_t i = 0;

				for (; i + 8 <= count; i += 8)
				{
					const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pDst + i));
					const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pSrc + i));
					const __m128i s = _mm_add_epi16(a, b);
					const __m128i c = _mm_max_epi16(vmin, _mm_min_epi16(vmax, s));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pDst + i), c);
				}

#pragma loop(no_vector)
				for (; i < count; ++i)
					pDst[i] = ClampAct32(static_cast<int32_t>(pDst[i]) + static_cast<int32_t>(pSrc[i]));
			}
			else
			{
#pragma loop(no_vector)
				for (int32_t i = 0; i < count; ++i)
					pDst[i] = ClampAct32(static_cast<int32_t>(pDst[i]) + static_cast<int32_t>(pSrc[i]));
			}
		}

		void AddClampOut(const int16_t* pA, const int16_t* pB, int32_t count, int16_t* pOut, Phv2Backend backend) noexcept
		{
			if (backend == Phv2Backend::SSE2)
			{
				const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
				const __m128i vmax = _mm_set1_epi16(Phv2ActMax);
				int32_t i = 0;

				for (; i + 8 <= count; i += 8)
				{
					const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pA + i));
					const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pB + i));
					const __m128i s = _mm_add_epi16(va, vb);
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pOut + i), _mm_max_epi16(vmin, _mm_min_epi16(vmax, s)));
				}

#pragma loop(no_vector)
				for (; i < count; ++i)
					pOut[i] = ClampAct32(static_cast<int32_t>(pA[i]) + static_cast<int32_t>(pB[i]));
			}
			else
			{
#pragma loop(no_vector)
				for (int32_t i = 0; i < count; ++i)
					pOut[i] = ClampAct32(static_cast<int32_t>(pA[i]) + static_cast<int32_t>(pB[i]));
			}
		}

		void Add3ClampOut(const int16_t* pA, const int16_t* pB, const int16_t* pC, int32_t count, int16_t* pOut, Phv2Backend backend) noexcept
		{
			if (backend == Phv2Backend::SSE2)
			{
				const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
				const __m128i vmax = _mm_set1_epi16(Phv2ActMax);
				int32_t i = 0;

				for (; i + 8 <= count; i += 8)
				{
					const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pA + i));
					const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pB + i));
					const __m128i vc = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pC + i));
					const __m128i ab = _mm_add_epi16(va, vb);
					const __m128i abSgn = _mm_srai_epi16(ab, 15);
					const __m128i cSgn = _mm_srai_epi16(vc, 15);
					const __m128i sumLo = _mm_add_epi32(_mm_unpacklo_epi16(ab, abSgn), _mm_unpacklo_epi16(vc, cSgn));
					const __m128i sumHi = _mm_add_epi32(_mm_unpackhi_epi16(ab, abSgn), _mm_unpackhi_epi16(vc, cSgn));
					const __m128i packed = _mm_packs_epi32(sumLo, sumHi);
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pOut + i), _mm_max_epi16(vmin, _mm_min_epi16(vmax, packed)));
				}

#pragma loop(no_vector)
				for (; i < count; ++i)
					pOut[i] = ClampAct32(static_cast<int32_t>(pA[i]) + static_cast<int32_t>(pB[i]) + static_cast<int32_t>(pC[i]));
			}
			else
			{
#pragma loop(no_vector)
				for (int32_t i = 0; i < count; ++i)
					pOut[i] = ClampAct32(static_cast<int32_t>(pA[i]) + static_cast<int32_t>(pB[i]) + static_cast<int32_t>(pC[i]));
			}
		}

		void GeluInplace(int16_t* pData, int32_t count) noexcept
		{
#pragma loop(no_vector)
			for (int32_t i = 0; i < count; ++i)
				pData[i] = Phv2GeluQ10(pData[i]);
		}

		template <bool HasEdgeBias>
		void MultiHeadAttentionImpl(
			const int16_t* pQ, int32_t nQ,
			const int16_t* pK, int32_t nK,
			const int16_t* pV,
			int32_t D, int32_t nHeads, int64_t invSqrtQ30,
			const uint16_t* pEdgeMatrix,
			const int32_t* pGraphEdgeBias,
			int16_t* pOut, Phv2Backend backend) noexcept
		{
			const int32_t dHead = D / nHeads;
			const int32_t invSqrt32 = static_cast<int32_t>(invSqrtQ30);
			int32_t scores[Phv2MaxSeqTokens + 1];
			uint64_t eVals[Phv2MaxSeqTokens + 1];
			int16_t pQ14[Phv2MaxSeqTokens + 2];

			for (int32_t h = 0; h < nHeads; ++h)
			{
				const int32_t off = h * dHead;
				const int32_t* pHeadBias = HasEdgeBias ? (pGraphEdgeBias + static_cast<size_t>(h) * 256u) : nullptr;

				const bool usePackedV = (backend == Phv2Backend::SSE2) && (nQ >= 4) && (nK <= Phv2MaxSeqTokens + 1) && (dHead <= 32);
				const int32_t nVPairs = (nK + 1) >> 1;
				int16_t vPacked[((Phv2MaxSeqTokens + 2) / 2) * 32 * 2];

				if (usePackedV)
				{
					const __m128i zero = _mm_setzero_si128();
					int16_t* pVp = vPacked;

					for (int32_t j = 0; j < nK; j += 2)
					{
						const int16_t* pV0 = pV + static_cast<size_t>(j) * static_cast<size_t>(D) + off;
						const bool hasV1 = (j + 1 < nK);
						const int16_t* pV1 = hasV1 ? (pV0 + D) : nullptr;

						for (int32_t d = 0; d < dHead; d += 8)
						{
							const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pV0 + d));
							const __m128i b = hasV1 ? _mm_loadu_si128(reinterpret_cast<const __m128i*>(pV1 + d)) : zero;
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pVp + 0), _mm_unpacklo_epi16(a, b));
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pVp + 8), _mm_unpackhi_epi16(a, b));
							pVp += 16;
						}
					}
				}

				for (int32_t i = 0; i < nQ; ++i)
				{
					const int16_t* pQRow = pQ + static_cast<size_t>(i) * static_cast<size_t>(D) + off;
					const uint16_t* pEdgeRow = HasEdgeBias ? (pEdgeMatrix + static_cast<size_t>(i) * Phv2MaxSpatialNodes) : nullptr;
					int32_t zMax = INT32_MIN;

					if (backend == Phv2Backend::SSE2 && dHead == 16)
					{
						const __m128i q0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pQRow));
						const __m128i q1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pQRow + 8));
						const int16_t* pKCur = pK + off;

						for (int32_t j = 0; j < nK; ++j)
						{
							const __m128i p0 = _mm_madd_epi16(q0, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pKCur)));
							const __m128i p1 = _mm_madd_epi16(q1, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pKCur + 8)));
							const __m128i s4 = _mm_add_epi32(p0, p1);
							const __m128i s2 = _mm_add_epi32(s4, _mm_shuffle_epi32(s4, _MM_SHUFFLE(1, 0, 3, 2)));
							const int64_t dotQ20 = static_cast<int64_t>(_mm_cvtsi128_si32(s2))
								+ static_cast<int64_t>(_mm_cvtsi128_si32(_mm_shuffle_epi32(s2, _MM_SHUFFLE(1, 1, 1, 1))));
							pKCur += D;

							const int32_t dotQ16 = static_cast<int32_t>(((dotQ20 >> 3) + 1) >> 1);
							const int64_t scaledProd = __emul(dotQ16, invSqrt32);
							int64_t logit64 = ((scaledProd >> 29) + 1) >> 1;

							if constexpr (HasEdgeBias)
							{
								const uint16_t edge = pEdgeRow[j];
								const uint32_t relBiasIdx = (((static_cast<uint32_t>(edge) >> 10) & 0x3Fu) << 2)
									| ((static_cast<uint32_t>(edge) & 0x0Fu) >> 2);
								logit64 += static_cast<int64_t>(pHeadBias[relBiasIdx]);
							}

							const int32_t sc = Phv2SatI32(logit64);
							scores[j] = sc;

							if (sc > zMax)
								zMax = sc;
						}
					}
					else if (backend == Phv2Backend::SSE2 && dHead == 32)
					{
						const __m128i q0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pQRow));
						const __m128i q1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pQRow + 8));
						const __m128i q2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pQRow + 16));
						const __m128i q3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pQRow + 24));
						const int16_t* pKCur = pK + off;

						for (int32_t j = 0; j < nK; ++j)
						{
							const __m128i p01 = _mm_add_epi32(
								_mm_madd_epi16(q0, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pKCur))),
								_mm_madd_epi16(q1, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pKCur + 8))));
							const __m128i p23 = _mm_add_epi32(
								_mm_madd_epi16(q2, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pKCur + 16))),
								_mm_madd_epi16(q3, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pKCur + 24))));
							const __m128i s4 = _mm_add_epi32(p01, p23);
							const int64_t dotQ20 = static_cast<int64_t>(_mm_cvtsi128_si32(s4))
								+ static_cast<int64_t>(_mm_cvtsi128_si32(_mm_shuffle_epi32(s4, _MM_SHUFFLE(1, 1, 1, 1))))
								+ static_cast<int64_t>(_mm_cvtsi128_si32(_mm_shuffle_epi32(s4, _MM_SHUFFLE(2, 2, 2, 2))))
								+ static_cast<int64_t>(_mm_cvtsi128_si32(_mm_shuffle_epi32(s4, _MM_SHUFFLE(3, 3, 3, 3))));
							pKCur += D;

							const int32_t dotQ16 = static_cast<int32_t>(((dotQ20 >> 3) + 1) >> 1);
							const int64_t scaledProd = __emul(dotQ16, invSqrt32);
							int64_t logit64 = ((scaledProd >> 29) + 1) >> 1;

							if constexpr (HasEdgeBias)
							{
								const uint16_t edge = pEdgeRow[j];
								const uint32_t relBiasIdx = (((static_cast<uint32_t>(edge) >> 10) & 0x3Fu) << 2)
									| ((static_cast<uint32_t>(edge) & 0x0Fu) >> 2);
								logit64 += static_cast<int64_t>(pHeadBias[relBiasIdx]);
							}

							const int32_t sc = Phv2SatI32(logit64);
							scores[j] = sc;

							if (sc > zMax)
								zMax = sc;
						}
					}
					else
					{
						for (int32_t j = 0; j < nK; ++j)
						{
							const int16_t* pKRow = pK + static_cast<size_t>(j) * static_cast<size_t>(D) + off;
							int64_t dotQ20 = 0;

							if (backend == Phv2Backend::SSE2)
							{
								__m128i sum64 = _mm_setzero_si128();

								for (int32_t d = 0; d < dHead; d += 8)
								{
									const __m128i qv = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pQRow + d));
									const __m128i kv = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pKRow + d));
									const __m128i prod = _mm_madd_epi16(qv, kv);
									const __m128i sgn = _mm_srai_epi32(prod, 31);
									sum64 = _mm_add_epi64(sum64, _mm_unpacklo_epi32(prod, sgn));
									sum64 = _mm_add_epi64(sum64, _mm_unpackhi_epi32(prod, sgn));
								}

								int64_t lanes[2];
								_mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), sum64);
								dotQ20 = lanes[0] + lanes[1];
							}
							else
							{
#pragma loop(no_vector)
								for (int32_t d = 0; d < dHead; ++d)
									dotQ20 += static_cast<int64_t>(pQRow[d]) * static_cast<int64_t>(pKRow[d]);
							}

							const int32_t dotQ16 = static_cast<int32_t>(((dotQ20 >> 3) + 1) >> 1);
							const int64_t scaledProd = __emul(dotQ16, invSqrt32);
							int64_t logit64 = ((scaledProd >> 29) + 1) >> 1;

							if constexpr (HasEdgeBias)
							{
								const uint16_t edge = pEdgeRow[j];
								const uint32_t relBiasIdx = (((static_cast<uint32_t>(edge) >> 10) & 0x3Fu) << 2)
									| ((static_cast<uint32_t>(edge) & 0x0Fu) >> 2);
								logit64 += static_cast<int64_t>(pHeadBias[relBiasIdx]);
							}

							const int32_t sc = Phv2SatI32(logit64);
							scores[j] = sc;

							if (sc > zMax)
								zMax = sc;
						}
					}

					uint64_t sumE = 0ULL;

#pragma loop(no_vector)
					for (int32_t j = 0; j < nK; ++j)
					{
						const int64_t gap = static_cast<int64_t>(zMax) - static_cast<int64_t>(scores[j]);

						if (gap >= 1408181LL)
						{
							eVals[j] = 0ULL;
							continue;
						}

						const int64_t gp = __emul(static_cast<int32_t>(gap), static_cast<int32_t>(Phv2Log2eQ30));
						const uint64_t ev = static_cast<uint64_t>(Phv2Exp2NegQ30(((gp >> 29) + 1) >> 1));
						eVals[j] = ev;
						sumE += ev;
					}

					const uint32_t rcp = static_cast<uint32_t>((1ULL << 61) / sumE);
					const uint64_t halfSumE = sumE >> 1;
					const uint32_t sumLo = static_cast<uint32_t>(sumE);
					const uint32_t sumHi = static_cast<uint32_t>(sumE >> 32);

#pragma loop(no_vector)
					for (int32_t j = 0; j < nK; ++j)
					{
						const uint64_t ev = eVals[j];

						if (ev == 0ULL)
						{
							pQ14[j] = 0;
							continue;
						}

						const uint64_t num = (ev << 14) + halfSumE;
						uint32_t q = static_cast<uint32_t>(__emulu(static_cast<uint32_t>(num >> 14), rcp) >> 47);
						const uint64_t prod = __emulu(q, sumLo) + (static_cast<uint64_t>(q * sumHi) << 32);

						if (num - prod >= sumE)
							++q;

						pQ14[j] = static_cast<int16_t>(q);
					}

					if ((nK & 1) != 0)
						pQ14[nK] = 0;

					int16_t* pOutRow = pOut + static_cast<size_t>(i) * static_cast<size_t>(D) + off;

					if (usePackedV && dHead == 16)
					{
						const __m128i ones = _mm_set1_epi32(1);
						const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
						const __m128i vmax = _mm_set1_epi16(Phv2ActMax);
						__m128i a0 = _mm_setzero_si128();
						__m128i a1 = _mm_setzero_si128();
						__m128i a2 = _mm_setzero_si128();
						__m128i a3 = _mm_setzero_si128();
						const int16_t* pVp = vPacked;

						for (int32_t pk = 0; pk < nVPairs; ++pk, pVp += 32)
						{
							const uint32_t pairP = static_cast<uint32_t>(static_cast<uint16_t>(pQ14[pk * 2]))
								| (static_cast<uint32_t>(static_cast<uint16_t>(pQ14[pk * 2 + 1])) << 16);
							const __m128i pv = _mm_set1_epi32(static_cast<int32_t>(pairP));
							a0 = _mm_add_epi32(a0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 0)), pv));
							a1 = _mm_add_epi32(a1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 8)), pv));
							a2 = _mm_add_epi32(a2, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 16)), pv));
							a3 = _mm_add_epi32(a3, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 24)), pv));
						}

						a0 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a0, 13), ones), 1);
						a1 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a1, 13), ones), 1);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(pOutRow), _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(a0, a1))));
						a2 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a2, 13), ones), 1);
						a3 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a3, 13), ones), 1);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(pOutRow + 8), _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(a2, a3))));
					}
					else if (usePackedV && dHead == 32)
					{
						const __m128i ones = _mm_set1_epi32(1);
						const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
						const __m128i vmax = _mm_set1_epi16(Phv2ActMax);

						for (int32_t half = 0; half < 2; ++half)
						{
							__m128i a0 = _mm_setzero_si128();
							__m128i a1 = _mm_setzero_si128();
							__m128i a2 = _mm_setzero_si128();
							__m128i a3 = _mm_setzero_si128();
							const int16_t* pVp = vPacked + half * 32;

							for (int32_t pk = 0; pk < nVPairs; ++pk, pVp += 64)
							{
								const uint32_t pairP = static_cast<uint32_t>(static_cast<uint16_t>(pQ14[pk * 2]))
									| (static_cast<uint32_t>(static_cast<uint16_t>(pQ14[pk * 2 + 1])) << 16);
								const __m128i pv = _mm_set1_epi32(static_cast<int32_t>(pairP));
								a0 = _mm_add_epi32(a0, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 0)), pv));
								a1 = _mm_add_epi32(a1, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 8)), pv));
								a2 = _mm_add_epi32(a2, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 16)), pv));
								a3 = _mm_add_epi32(a3, _mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pVp + 24)), pv));
							}

							const int32_t dOff = half * 16;
							a0 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a0, 13), ones), 1);
							a1 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a1, 13), ones), 1);
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pOutRow + dOff), _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(a0, a1))));
							a2 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a2, 13), ones), 1);
							a3 = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a3, 13), ones), 1);
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pOutRow + dOff + 8), _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(a2, a3))));
						}
					}
					else if (backend == Phv2Backend::SSE2)
					{
						const __m128i ones = _mm_set1_epi32(1);
						const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
						const __m128i vmax = _mm_set1_epi16(Phv2ActMax);

						int32_t d = 0;

						for (; d + 16 <= dHead; d += 16)
						{
							__m128i acc0Lo = _mm_setzero_si128();
							__m128i acc0Hi = _mm_setzero_si128();
							__m128i acc1Lo = _mm_setzero_si128();
							__m128i acc1Hi = _mm_setzero_si128();
							const int16_t* pVCur = pV + off + d;

							for (int32_t j = 0; j < nK; ++j, pVCur += D)
							{
								const __m128i pv = _mm_set1_epi16(pQ14[j]);

								const __m128i vv0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pVCur));
								const __m128i lo0 = _mm_mullo_epi16(pv, vv0);
								const __m128i hi0 = _mm_mulhi_epi16(pv, vv0);
								acc0Lo = _mm_add_epi32(acc0Lo, _mm_unpacklo_epi16(lo0, hi0));
								acc0Hi = _mm_add_epi32(acc0Hi, _mm_unpackhi_epi16(lo0, hi0));

								const __m128i vv1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pVCur + 8));
								const __m128i lo1 = _mm_mullo_epi16(pv, vv1);
								const __m128i hi1 = _mm_mulhi_epi16(pv, vv1);
								acc1Lo = _mm_add_epi32(acc1Lo, _mm_unpacklo_epi16(lo1, hi1));
								acc1Hi = _mm_add_epi32(acc1Hi, _mm_unpackhi_epi16(lo1, hi1));
							}

							acc0Lo = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(acc0Lo, 13), ones), 1);
							acc0Hi = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(acc0Hi, 13), ones), 1);
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pOutRow + d),
								_mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(acc0Lo, acc0Hi))));

							acc1Lo = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(acc1Lo, 13), ones), 1);
							acc1Hi = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(acc1Hi, 13), ones), 1);
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pOutRow + d + 8),
								_mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(acc1Lo, acc1Hi))));
						}

						for (; d < dHead; d += 8)
						{
							__m128i accLo = _mm_setzero_si128();
							__m128i accHi = _mm_setzero_si128();
							const int16_t* pVCur = pV + off + d;

							for (int32_t j = 0; j < nK; ++j, pVCur += D)
							{
								const __m128i pv = _mm_set1_epi16(pQ14[j]);
								const __m128i vv = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pVCur));
								const __m128i lo16 = _mm_mullo_epi16(pv, vv);
								const __m128i hi16 = _mm_mulhi_epi16(pv, vv);
								accLo = _mm_add_epi32(accLo, _mm_unpacklo_epi16(lo16, hi16));
								accHi = _mm_add_epi32(accHi, _mm_unpackhi_epi16(lo16, hi16));
							}

							accLo = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(accLo, 13), ones), 1);
							accHi = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(accHi, 13), ones), 1);
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pOutRow + d),
								_mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(accLo, accHi))));
						}
					}
					else
					{
						for (int32_t d = 0; d < dHead; ++d)
						{
							int32_t acc = 0;

#pragma loop(no_vector)
							for (int32_t j = 0; j < nK; ++j)
							{
								const int16_t* pVRow = pV + static_cast<size_t>(j) * static_cast<size_t>(D) + off;
								acc += static_cast<int32_t>(pQ14[j]) * static_cast<int32_t>(pVRow[d]);
							}

							pOutRow[d] = Phv2ClampAct(Phv2RoundShift64(static_cast<int64_t>(acc), 14));
						}
					}
				}
			}
		}

		inline void MultiHeadAttention(
			const int16_t* pQ, int32_t nQ,
			const int16_t* pK, int32_t nK,
			const int16_t* pV,
			int32_t D, int32_t nHeads, int64_t invSqrtQ30,
			int16_t* pOut, Phv2Backend backend) noexcept
		{
			MultiHeadAttentionImpl<false>(pQ, nQ, pK, nK, pV, D, nHeads, invSqrtQ30, nullptr, nullptr, pOut, backend);
		}

		int32_t PointerDotQ16(
			const int16_t* pQ, const int16_t* pK, int32_t D,
			int64_t invSqrtDQ30, int32_t biasQ16, Phv2Backend backend) noexcept
		{
			int64_t dotQ20 = 0;

			if (backend == Phv2Backend::SSE2)
			{
				__m128i sum64 = _mm_setzero_si128();
				int32_t d = 0;

				for (; d + 32 <= D; d += 32)
				{
					const __m128i p01 = _mm_add_epi32(
						_mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pQ + d)),      _mm_loadu_si128(reinterpret_cast<const __m128i*>(pK + d))),
						_mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pQ + d + 8)),  _mm_loadu_si128(reinterpret_cast<const __m128i*>(pK + d + 8))));
					const __m128i p23 = _mm_add_epi32(
						_mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pQ + d + 16)), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pK + d + 16))),
						_mm_madd_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pQ + d + 24)), _mm_loadu_si128(reinterpret_cast<const __m128i*>(pK + d + 24))));
					const __m128i s4 = _mm_add_epi32(p01, p23);
					const __m128i sgn = _mm_srai_epi32(s4, 31);
					sum64 = _mm_add_epi64(sum64, _mm_unpacklo_epi32(s4, sgn));
					sum64 = _mm_add_epi64(sum64, _mm_unpackhi_epi32(s4, sgn));
				}

				for (; d < D; d += 8)
				{
					const __m128i prod = _mm_madd_epi16(
						_mm_loadu_si128(reinterpret_cast<const __m128i*>(pQ + d)),
						_mm_loadu_si128(reinterpret_cast<const __m128i*>(pK + d)));
					const __m128i sgn = _mm_srai_epi32(prod, 31);
					sum64 = _mm_add_epi64(sum64, _mm_unpacklo_epi32(prod, sgn));
					sum64 = _mm_add_epi64(sum64, _mm_unpackhi_epi32(prod, sgn));
				}

				int64_t lanes[2];
				_mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), sum64);
				dotQ20 = lanes[0] + lanes[1];
			}
			else
			{
#pragma loop(no_vector)
				for (int32_t d = 0; d < D; ++d)
					dotQ20 += static_cast<int64_t>(pQ[d]) * static_cast<int64_t>(pK[d]);
			}

			const int64_t dotQ16 = Phv2RoundShift64(dotQ20, 4);
			const int64_t prod = (D <= 128)
				? __emul(static_cast<int32_t>(dotQ16), static_cast<int32_t>(invSqrtDQ30))
				: (dotQ16 * invSqrtDQ30);
			const int64_t scaled = Phv2RoundShift64(prod, 30);
			return Phv2SatI32(scaled + static_cast<int64_t>(biasQ16));
		}

		void ComputeConfidenceQ16(
			const int32_t* pScores, int32_t nCand, int32_t temperatureInvQ16,
			int32_t& outBestIdx, int32_t& outConfQ16) noexcept
		{
			int32_t bestIdx = 0;

#pragma loop(no_vector)
			for (int32_t m = 1; m < nCand; ++m)
			{
				if (pScores[m] > pScores[bestIdx])
					bestIdx = m;
			}

			int64_t sumExp = 0;
			const int32_t bestScore = pScores[bestIdx];
			const int64_t tempInv = static_cast<int64_t>(temperatureInvQ16);

#pragma loop(no_vector)
			for (int32_t m = 0; m < nCand; ++m)
			{
				int64_t gap = static_cast<int64_t>(bestScore) - static_cast<int64_t>(pScores[m]);

				if (gap > 33554432LL)
					gap = 33554432LL;

				int64_t scaled = Phv2RoundShift64(gap * tempInv, 16);

				if (scaled > 2097152LL)
					scaled = 2097152LL;

				sumExp += Phv2Exp2NegQ30(Phv2RoundShift64(scaled * Phv2Log2eQ30, 30));
			}

			outBestIdx = bestIdx;
			outConfQ16 = static_cast<int32_t>(RoundDivideU64(1ULL << 46, static_cast<uint64_t>(sumExp)));
		}
	}

	void Phv2Model::Clear() noexcept
	{
		this->Loaded = false;
		this->Head = Phv2ModelHeader {};
		this->TotalParams = 0u;
		this->InvSqrtDHead = 0;
		this->InvSqrtDHeadG = 0;
		this->InvSqrtDModel = 0;
		this->QueueEmb.clear();
		this->TokTypeEmb.clear();
		this->TokPosEmb.clear();
		this->LatentsInit.clear();
		this->SitFc1 = Phv2QLinearLayer {};
		this->SitFc2 = Phv2QLinearLayer {};
		this->TokProj = Phv2QLinearLayer {};
		this->PercQNorm.clear();
		this->PercKvNorm.clear();
		this->PercWq = Phv2QLinearLayer {};
		this->PercWk = Phv2QLinearLayer {};
		this->PercWv = Phv2QLinearLayer {};
		this->PercWo = Phv2QLinearLayer {};
		this->Layers.clear();
		this->FinalNorm.clear();
		this->CandStaticProj = Phv2QLinearLayer {};
		this->CandDynProj = Phv2QLinearLayer {};
		this->CandNorm.clear();
		this->HeadWk = Phv2QLinearLayer {};
		this->HeadWv = Phv2QLinearLayer {};
		this->ScoreFc1 = Phv2QLinearLayer {};
		this->ScoreFc2 = Phv2QLinearLayer {};
		this->GraphNorm.clear();
		this->GraphEdgeBias.clear();
		this->GraphWq = Phv2QLinearLayer {};
		this->GraphWk = Phv2QLinearLayer {};
		this->GraphWv = Phv2QLinearLayer {};
		this->GraphWo = Phv2QLinearLayer {};
		this->TacPrimFc = Phv2QLinearLayer {};
		this->TacPrimEmb.clear();
		this->TacNodeWq = Phv2QLinearLayer {};
		this->TacNodeWk = Phv2QLinearLayer {};
		this->TacNodeBias.clear();
		this->TacSubFc1 = Phv2QLinearLayer {};
		this->TacRoleWq = Phv2QLinearLayer {};
		this->TacRoleWk = Phv2QLinearLayer {};
		this->TacRoleBias.clear();
		this->TacFracFc = Phv2QLinearLayer {};
		this->TacPostureFc = Phv2QLinearLayer {};
	}

	Phv2Refusal Phv2Model::Load(
		const uint8_t* pBytes,
		size_t size,
		uint64_t expectedSchemaHash,
		uint64_t expectedRulesSignature) noexcept
	{
		this->Clear();

		if (!pBytes || size < Phv2HeaderSize || size > Phv2MaxFileSize)
			return Phv2Refusal::Unreadable;

		if (std::memcmp(pBytes, Phv2MagicBytes, 8u) != 0)
			return Phv2Refusal::Magic;

		const uint32_t version = ReadU32(pBytes + 8);
		const uint32_t flags = ReadU32(pBytes + 12);

		if (version == Phv2FormatVersionV1)
		{
			if (flags != 0u)
				return Phv2Refusal::Magic;
		}
		else if (version == Phv2FormatVersionV2)
		{
			if ((flags & ~Phv2FlagsV2Mask) != 0u)
				return Phv2Refusal::Magic;
		}
		else
		{
			return Phv2Refusal::Magic;
		}

		const uint32_t totalBytes = ReadU32(pBytes + 16);

		if (static_cast<size_t>(totalBytes) != size)
			return Phv2Refusal::SizeMismatch;

		const uint64_t expectedHash = ReadU64(pBytes + 24);

		if (Phv2Fnv1a64(pBytes + 32, size - 32u) != expectedHash)
			return Phv2Refusal::HashMismatch;

		for (int i = 0; i < 8; ++i)
		{
			if (ReadU32(pBytes + 96 + static_cast<size_t>(i) * 4u) != 0u)
				return Phv2Refusal::ReservedNonZero;
		}

		Phv2ModelHeader h {};
		h.Version = version;
		h.Flags = flags;
		h.TotalBytes = totalBytes;
		h.ArchId = ReadU32(pBytes + 20);
		h.PayloadFnv1a64 = expectedHash;
		h.FeatureSchemaHash = ReadU64(pBytes + 32);
		h.RulesSignature = ReadU64(pBytes + 40);
		h.Seed = ReadU64(pBytes + 48);

		h.DModel = ReadU16(pBytes + 56);
		h.NLatents = ReadU16(pBytes + 58);
		h.NLayers = ReadU16(pBytes + 60);
		h.NHeads = ReadU16(pBytes + 62);
		h.NExperts = ReadU16(pBytes + 64);
		h.TopK = ReadU16(pBytes + 66);
		h.DFf = ReadU16(pBytes + 68);
		h.DScoreHidden = ReadU16(pBytes + 70);
		h.DSitIn = ReadU16(pBytes + 72);
		h.DTokIn = ReadU16(pBytes + 74);
		h.DCandStatic = ReadU16(pBytes + 76);
		h.DCandDyn = ReadU16(pBytes + 78);
		h.MaxSeqTokens = ReadU16(pBytes + 80);
		h.NTokTypes = ReadU16(pBytes + 82);
		h.NQueues = ReadU16(pBytes + 84);
		h.MaxCandidates = ReadU16(pBytes + 86);

		h.TemperatureInvQ16 = ReadI32(pBytes + 88);
		h.TauQ16 = ReadI32(pBytes + 92);

		if (h.DModel < Phv2MinDModel || h.DModel > Phv2MaxDModel || (h.DModel % 16u) != 0u)
			return Phv2Refusal::Dimensions;

		if (h.NLatents < 1u || h.NLatents > Phv2MaxLatents)
			return Phv2Refusal::Dimensions;

		if (h.NLayers < 1u || h.NLayers > Phv2MaxLayers)
			return Phv2Refusal::Dimensions;

		if (h.NHeads < 1u || h.NHeads > Phv2MaxHeads || (h.DModel % h.NHeads) != 0u)
			return Phv2Refusal::Dimensions;

		const uint16_t dHead = h.DHead();

		if (dHead < Phv2MinDHead || dHead > Phv2MaxDHead || (dHead % 8u) != 0u)
			return Phv2Refusal::Dimensions;

		if (h.NExperts < 1u || h.NExperts > Phv2MaxExperts)
			return Phv2Refusal::Dimensions;

		if (h.TopK < 1u || h.TopK > Phv2MaxTopK || h.TopK > h.NExperts)
			return Phv2Refusal::Dimensions;

		if (h.DFf < Phv2MinDFf || h.DFf > Phv2MaxDFf || (h.DFf % 16u) != 0u)
			return Phv2Refusal::Dimensions;

		if (h.DScoreHidden < Phv2MinDScore || h.DScoreHidden > Phv2MaxDScore || (h.DScoreHidden % 16u) != 0u)
			return Phv2Refusal::Dimensions;

		if (h.DSitIn < 1u || h.DSitIn > Phv2MaxInputDim || h.DTokIn < 1u || h.DTokIn > Phv2MaxInputDim)
			return Phv2Refusal::Dimensions;

		if (h.DCandStatic < 1u || h.DCandStatic > Phv2MaxInputDim || h.DCandDyn < 1u || h.DCandDyn > Phv2MaxCandDyn)
			return Phv2Refusal::Dimensions;

		if (h.MaxSeqTokens < 1u || h.MaxSeqTokens > Phv2MaxSeqTokens)
			return Phv2Refusal::Dimensions;

		if (h.NTokTypes < 1u || h.NTokTypes > Phv2MaxTokTypes)
			return Phv2Refusal::Dimensions;

		if (h.NQueues < 1u || h.NQueues > Phv2MaxQueues)
			return Phv2Refusal::Dimensions;

		if (h.MaxCandidates < 1u || h.MaxCandidates > Phv2MaxCandidates)
			return Phv2Refusal::Dimensions;

		if (h.HasGraphRelBias())
		{
			const uint16_t dg = h.DGraph();

			if (dg < Phv2MinDModel || dg > 512u || (dg % 16u) != 0u || (dg % h.NHeads) != 0u)
				return Phv2Refusal::Dimensions;

			const uint16_t dHeadG = h.DHeadGraph();

			if (dHeadG < Phv2MinDHeadGraph || dHeadG > Phv2MaxDHead || (dHeadG % 8u) != 0u)
				return Phv2Refusal::Dimensions;
		}

		if (h.TemperatureInvQ16 < 1 || h.TemperatureInvQ16 > Phv2TempInvMax)
			return Phv2Refusal::Calibration;

		if (h.TauQ16 < 32768 || h.TauQ16 > 65536)
			return Phv2Refusal::Calibration;

		if ((expectedSchemaHash != 0ULL && h.FeatureSchemaHash != expectedSchemaHash)
			|| (expectedRulesSignature != 0ULL && h.RulesSignature != expectedRulesSignature))
		{
			return Phv2Refusal::SchemaMismatch;
		}

		ByteReader reader(pBytes + Phv2HeaderSize, size - Phv2HeaderSize);
		size_t params = 0u;
		const int32_t D = h.DModel;
		Phv2Refusal ref = Phv2Refusal::None;
		auto fail = [this](Phv2Refusal r) noexcept -> Phv2Refusal
		{
			this->Clear();
			return r;
		};

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(h.NQueues) * D, this->QueueEmb, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(h.NTokTypes) * D, this->TokTypeEmb, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(h.MaxSeqTokens) * D, this->TokPosEmb, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(h.NLatents) * D, this->LatentsInit, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, h.DSitIn, D, this->SitFc1, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, D, D, this->SitFc2, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, h.DTokIn, D, this->TokProj, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(D), this->PercQNorm, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(D), this->PercKvNorm, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, D, D, this->PercWq, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, D, D, this->PercWk, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, D, D, this->PercWv, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, D, D, this->PercWo, params)) != Phv2Refusal::None)
			return fail(ref);

		this->Layers.resize(h.NLayers);

		for (uint16_t l = 0u; l < h.NLayers; ++l)
		{
			Phv2BackboneLayer& blk = this->Layers[l];

			if ((ref = ReadI16Tensor(reader, static_cast<size_t>(D), blk.AttnNorm, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, blk.AttnWq, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, blk.AttnWk, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, blk.AttnWv, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, blk.AttnWo, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadI16Tensor(reader, static_cast<size_t>(D), blk.FfnNorm, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, h.NExperts, blk.MoeRouter, params)) != Phv2Refusal::None)
				return fail(ref);

			blk.Experts.resize(h.NExperts);

			for (uint16_t e = 0u; e < h.NExperts; ++e)
			{
				if ((ref = ReadQLinear(reader, D, h.DFf, blk.Experts[e].W1, params)) != Phv2Refusal::None)
					return fail(ref);

				if ((ref = ReadQLinear(reader, h.DFf, D, blk.Experts[e].W2, params)) != Phv2Refusal::None)
					return fail(ref);
			}
		}

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(D), this->FinalNorm, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, h.DCandStatic, D, this->CandStaticProj, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, h.DCandDyn, D, this->CandDynProj, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadI16Tensor(reader, static_cast<size_t>(D), this->CandNorm, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, D, D, this->HeadWk, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, D, D, this->HeadWv, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, 3 * D, h.DScoreHidden, this->ScoreFc1, params)) != Phv2Refusal::None)
			return fail(ref);

		if ((ref = ReadQLinear(reader, h.DScoreHidden, 1, this->ScoreFc2, params)) != Phv2Refusal::None)
			return fail(ref);

		if (h.HasGraphRelBias())
		{
			const int32_t Dg = h.DGraph();

			if ((ref = ReadI16Tensor(reader, static_cast<size_t>(D), this->GraphNorm, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadI32Tensor(reader, static_cast<size_t>(h.NHeads) * 256u, Phv2GraphBiasMax, this->GraphEdgeBias, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, Dg, this->GraphWq, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, Dg, this->GraphWk, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, Dg, this->GraphWv, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, Dg, D, this->GraphWo, params)) != Phv2Refusal::None)
				return fail(ref);
		}

		if (h.HasTacticalHead())
		{
			if ((ref = ReadQLinear(reader, D, Phv2NumPrimitives, this->TacPrimFc, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadI16Tensor(reader, static_cast<size_t>(Phv2NumPrimitives) * D, this->TacPrimEmb, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, this->TacNodeWq, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, this->TacNodeWk, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadI32Tensor(reader, static_cast<size_t>(Phv2NumPrimitives), Phv2BiasMax, this->TacNodeBias, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, 2 * D, D, this->TacSubFc1, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, this->TacRoleWq, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, D, this->TacRoleWk, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadI32Tensor(reader, static_cast<size_t>(Phv2NumForceRoles), Phv2BiasMax, this->TacRoleBias, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, Phv2NumForceFracs, this->TacFracFc, params)) != Phv2Refusal::None)
				return fail(ref);

			if ((ref = ReadQLinear(reader, D, Phv2NumPostures, this->TacPostureFc, params)) != Phv2Refusal::None)
				return fail(ref);
		}

		if (reader.Remaining() != 0u)
			return fail(Phv2Refusal::TruncatedOrExtra);

		const uint32_t sqrtQ24 = Phv2ISqrt64(static_cast<uint64_t>(dHead) << 48);
		this->InvSqrtDHead = Phv2RoundDivide64(1LL << 54, static_cast<int64_t>(sqrtQ24));

		if (h.HasGraphRelBias())
		{
			const uint32_t sqrtGQ24 = Phv2ISqrt64(static_cast<uint64_t>(h.DHeadGraph()) << 48);
			this->InvSqrtDHeadG = Phv2RoundDivide64(1LL << 54, static_cast<int64_t>(sqrtGQ24));
		}

		const uint32_t sqrtDQ24 = Phv2ISqrt64(static_cast<uint64_t>(D) << 48);
		this->InvSqrtDModel = Phv2RoundDivide64(1LL << 54, static_cast<int64_t>(sqrtDQ24));

		this->Head = h;
		this->TotalParams = params;
		this->Loaded = true;
		return Phv2Refusal::None;
	}

	void Phv2Workspace::Reserve(const Phv2Model& model) noexcept
	{
		if (model.IsLoaded())
			this->EnsureCapacity(model);
	}

	void Phv2Workspace::EnsureCapacity(const Phv2Model& model) noexcept
	{
		const Phv2ModelHeader& h = model.Header();
		const int32_t needD = h.DModel;
		const int32_t needL = h.NLatents;
		const int32_t needNIn = 1 + h.MaxSeqTokens;
		const int32_t needCand = std::max<int32_t>(h.MaxCandidates, Phv2MaxTickCands);
		const int32_t needDFf = h.DFf;
		const int32_t needDScore = h.DScoreHidden;
		const int32_t needExperts = h.NExperts;
		const int32_t needTopK = h.TopK;

		if (needD <= CapD && needL <= CapL && needNIn <= CapNIn && needCand <= CapCand
			&& needDFf <= CapDFf && needDScore <= CapDScore && needExperts <= CapExperts && needTopK <= CapTopK)
		{
			return;
		}

		CapD = std::max(CapD, needD);
		CapL = std::max(CapL, needL);
		CapNIn = std::max(CapNIn, needNIn);
		CapCand = std::max(CapCand, needCand);
		CapDFf = std::max(CapDFf, needDFf);
		CapDScore = std::max(CapDScore, needDScore);
		CapExperts = std::max(CapExperts, needExperts);
		CapTopK = std::max(CapTopK, needTopK);

		const int32_t maxTok = std::max({ CapL, CapNIn, CapCand, Phv2MaxSpatialNodes });
		const int32_t maxKv = std::max(CapNIn, Phv2MaxSpatialNodes);
		const int32_t maxQ = std::max({ CapL, CapCand, Phv2MaxSpatialNodes });

		Tokens.resize(static_cast<size_t>(CapNIn) * CapD);
		ActiveTokIn.resize(static_cast<size_t>(CapNIn) * Phv2MaxInputDim);
		ActiveTokens.resize(static_cast<size_t>(CapNIn) * CapD);
		SitTmp.resize(static_cast<size_t>(CapD));
		TokProjTmp.resize(static_cast<size_t>(CapNIn) * CapD);
		Latents.resize(static_cast<size_t>(CapL) * CapD);
		LatentsFinal.resize(static_cast<size_t>(CapL) * CapD);
		NormBufA.resize(static_cast<size_t>(maxTok) * CapD);
		NormBufB.resize(static_cast<size_t>(maxKv) * CapD);
		QBuf.resize(static_cast<size_t>(maxQ) * CapD);
		KBuf.resize(static_cast<size_t>(maxKv) * CapD);
		VBuf.resize(static_cast<size_t>(maxKv) * CapD);
		CtxBuf.resize(static_cast<size_t>(maxQ) * CapD);
		OutBuf.resize(static_cast<size_t>(std::max(CapL, Phv2MaxSpatialNodes)) * CapD);

		RouterLogits.resize(static_cast<size_t>(CapL) * CapExperts);
		MoeIn.resize(static_cast<size_t>(CapL) * CapD);
		MoeFf.resize(static_cast<size_t>(CapL) * CapDFf);
		MoeOut.resize(static_cast<size_t>(CapL) * CapD);
		ExpOutputs.resize(static_cast<size_t>(CapL) * CapTopK * CapD);

		CandStatBuf.resize(static_cast<size_t>(CapCand) * CapD);
		CandDynBuf.resize(static_cast<size_t>(CapCand) * CapD);
		CandNormBuf.resize(static_cast<size_t>(CapCand) * CapD);
		ScoreFeatBuf.resize(static_cast<size_t>(CapCand) * 3 * CapD);
		ScoreHidBuf.resize(static_cast<size_t>(CapCand) * CapDScore);
		ScoreOutBuf.resize(static_cast<size_t>(CapCand));

		TacG.resize(static_cast<size_t>(CapD));
		TacCtxP.resize(static_cast<size_t>(CapD));
		TacFeatPn.resize(static_cast<size_t>(2 * CapD));
		TacCtxPn.resize(static_cast<size_t>(CapD));
		TacQ.resize(static_cast<size_t>(CapD));
		TacK.resize(static_cast<size_t>(Phv2MaxSpatialNodes) * CapD);
		TacRoleIn.resize(static_cast<size_t>(Phv2NumForceRoles) * CapD);
	}

	Phv2Error Phv2Workspace::PrecomputeCandidateStatic(
		const Phv2Model& model,
		const int16_t* pCandStatic,
		int32_t numTypes,
		int16_t* pOutEmb,
		Phv2Backend backend) const noexcept
	{
		if (!model.IsLoaded())
			return Phv2Error::NotLoaded;

		if (!pCandStatic || !pOutEmb || numTypes < 1)
			return Phv2Error::InvalidCandidates;

		const size_t totalIn = static_cast<size_t>(numTypes) * static_cast<size_t>(model.Head.DCandStatic);

		if (!CheckActBounds(pCandStatic, totalIn))
			return Phv2Error::InputBounds;

		RunLinearAct(model.CandStaticProj, pCandStatic, numTypes, pOutEmb, backend);
		return Phv2Error::None;
	}

	Phv2Answer Phv2Workspace::Run(
		const Phv2Model& model,
		const Phv2PickInput& input,
		Phv2Backend backend,
		int16_t* pOutLatentsFinalQ10) noexcept
	{
		Phv2Answer ans {};

		if (!model.IsLoaded())
		{
			ans.Err = Phv2Error::NotLoaded;
			return ans;
		}

		const Phv2ModelHeader& h = model.Head;

		if (input.QueueId >= h.NQueues)
		{
			ans.Err = Phv2Error::InvalidQueue;
			return ans;
		}

		if (!input.SitIn || input.NumSeq < 0 || input.NumSeq > h.MaxSeqTokens)
		{
			ans.Err = Phv2Error::InvalidSequence;
			return ans;
		}

		if (input.NumSeq > 0 && (!input.SeqTokens || !input.SeqTypes))
		{
			ans.Err = Phv2Error::InvalidSequence;
			return ans;
		}

		if (input.NumCand < 1 || input.NumCand > h.MaxCandidates || !input.CandDyn)
		{
			ans.Err = Phv2Error::InvalidCandidates;
			return ans;
		}

		if (!input.CandStaticPrecomputed && !input.CandStatic)
		{
			ans.Err = Phv2Error::InvalidCandidates;
			return ans;
		}

		if (!CheckActBounds(input.SitIn, h.DSitIn))
		{
			ans.Err = Phv2Error::InputBounds;
			return ans;
		}

		if (input.NumSeq > 0)
		{
			for (int32_t t = 0; t < input.NumSeq; ++t)
			{
				if (input.SeqTypes[t] >= h.NTokTypes)
				{
					ans.Err = Phv2Error::InvalidSequence;
					return ans;
				}
			}

			if (!CheckActBounds(input.SeqTokens, static_cast<size_t>(input.NumSeq) * h.DTokIn))
			{
				ans.Err = Phv2Error::InputBounds;
				return ans;
			}
		}

		if (input.CandStaticPrecomputed)
		{
			if (!CheckActBounds(input.CandStaticPrecomputed, static_cast<size_t>(input.NumCand) * h.DModel))
			{
				ans.Err = Phv2Error::InputBounds;
				return ans;
			}
		}
		else if (!CheckActBounds(input.CandStatic, static_cast<size_t>(input.NumCand) * h.DCandStatic))
		{
			ans.Err = Phv2Error::InputBounds;
			return ans;
		}

		if (!CheckActBounds(input.CandDyn, static_cast<size_t>(input.NumCand) * h.DCandDyn))
		{
			ans.Err = Phv2Error::InputBounds;
			return ans;
		}

		this->EnsureCapacity(model);

		const int32_t D = h.DModel;
		const int32_t L = h.NLatents;
		const int32_t nSeq = input.NumSeq;
		const int32_t nIn = 1 + nSeq;
		const int32_t nCand = input.NumCand;
		const int16_t* pQEmb = model.QueueEmb.data() + static_cast<size_t>(input.QueueId) * D;

		RunLinearAct(model.SitFc1, input.SitIn, 1, SitTmp.data(), backend);
		GeluInplace(SitTmp.data(), D);
		RunLinearAct(model.SitFc2, SitTmp.data(), 1, Tokens.data(), backend);
		AddClampInplace(Tokens.data(), pQEmb, D, backend);

		if (nSeq > 0)
		{
			RunLinearAct(model.TokProj, input.SeqTokens, nSeq, TokProjTmp.data(), backend);

			for (int32_t t = 0; t < nSeq; ++t)
			{
				const int16_t* pProjRow = TokProjTmp.data() + static_cast<size_t>(t) * D;
				const int16_t* pPosRow = model.TokPosEmb.data() + static_cast<size_t>(t) * D;
				const int16_t* pTypRow = model.TokTypeEmb.data() + static_cast<size_t>(input.SeqTypes[t]) * D;
				int16_t* pDstRow = Tokens.data() + static_cast<size_t>(1 + t) * D;
				Add3ClampOut(pProjRow, pPosRow, pTypRow, D, pDstRow, backend);
			}
		}

		std::memcpy(Latents.data(), model.LatentsInit.data(), static_cast<size_t>(L) * D * sizeof(int16_t));
		RmsNorm(Latents.data(), model.PercQNorm.data(), L, D, NormBufA.data(), backend);
		RmsNorm(Tokens.data(), model.PercKvNorm.data(), nIn, D, NormBufB.data(), backend);
		RunLinearAct(model.PercWq, NormBufA.data(), L, QBuf.data(), backend);
		RunLinearAct2(model.PercWk, model.PercWv, NormBufB.data(), nIn, KBuf.data(), VBuf.data(), backend);
		MultiHeadAttention(QBuf.data(), L, KBuf.data(), nIn, VBuf.data(), D, h.NHeads, model.InvSqrtDHead, CtxBuf.data(), backend);
		RunLinearAct(model.PercWo, CtxBuf.data(), L, OutBuf.data(), backend);
		AddClampInplace(Latents.data(), OutBuf.data(), L * D, backend);

		int32_t selected[Phv2MaxLatents][Phv2MaxTopK];
		int32_t wQ15[Phv2MaxLatents][Phv2MaxTopK];
		uint8_t expLatentIdx[Phv2MaxExperts][Phv2MaxLatents];
		uint8_t expSlotIdx[Phv2MaxExperts][Phv2MaxLatents];
		uint8_t expCount[Phv2MaxExperts];

		for (uint16_t l = 0u; l < h.NLayers; ++l)
		{
			const Phv2BackboneLayer& blk = model.Layers[l];

			RmsNorm(Latents.data(), blk.AttnNorm.data(), L, D, NormBufA.data(), backend);
			RunLinearAct3(blk.AttnWq, blk.AttnWk, blk.AttnWv, NormBufA.data(), L, QBuf.data(), KBuf.data(), VBuf.data(), backend);
			MultiHeadAttention(QBuf.data(), L, KBuf.data(), L, VBuf.data(), D, h.NHeads, model.InvSqrtDHead, CtxBuf.data(), backend);
			RunLinearAct(blk.AttnWo, CtxBuf.data(), L, OutBuf.data(), backend);
			AddClampInplace(Latents.data(), OutBuf.data(), L * D, backend);

			RmsNorm(Latents.data(), blk.FfnNorm.data(), L, D, NormBufA.data(), backend);
			RunLinearLogit(blk.MoeRouter, NormBufA.data(), L, RouterLogits.data(), backend);
			std::memset(expCount, 0, h.NExperts);

			for (int32_t t = 0; t < L; ++t)
			{
				const int32_t* pRLog = RouterLogits.data() + static_cast<size_t>(t) * h.NExperts;

				for (int32_t k = 0; k < h.TopK; ++k)
				{
					int32_t best = -1;

					for (int32_t e = 0; e < h.NExperts; ++e)
					{
						bool used = false;

						for (int32_t prev = 0; prev < k; ++prev)
						{
							if (selected[t][prev] == e)
							{
								used = true;
								break;
							}
						}

						if (used)
							continue;

						if (best == -1 || pRLog[e] > pRLog[best])
							best = e;
					}

					selected[t][k] = best;
					const uint8_t pos = expCount[best]++;
					expLatentIdx[best][pos] = static_cast<uint8_t>(t);
					expSlotIdx[best][pos] = static_cast<uint8_t>(k);
				}

				int64_t eVals[Phv2MaxTopK];
				int64_t sumE = 0;
				const int32_t top0Val = pRLog[selected[t][0]];

				for (int32_t k = 0; k < h.TopK; ++k)
				{
					int64_t gap = static_cast<int64_t>(top0Val) - static_cast<int64_t>(pRLog[selected[t][k]]);

					if (gap > 2097152)
						gap = 2097152;

					const int64_t ev = Phv2Exp2NegQ30(Phv2RoundShift64(gap * Phv2Log2eQ30, 30));
					eVals[k] = ev;
					sumE += ev;
				}

				for (int32_t k = 0; k < h.TopK; ++k)
					wQ15[t][k] = static_cast<int32_t>(RoundDivideU64(static_cast<uint64_t>(eVals[k]) << 15, static_cast<uint64_t>(sumE)));
			}

			for (int32_t e = 0; e < h.NExperts; ++e)
			{
				const int32_t cnt = expCount[e];

				if (cnt == 0)
					continue;

				for (int32_t i = 0; i < cnt; ++i)
				{
					const int32_t t = expLatentIdx[e][i];
					std::memcpy(MoeIn.data() + static_cast<size_t>(i) * D, NormBufA.data() + static_cast<size_t>(t) * D, static_cast<size_t>(D) * sizeof(int16_t));
				}

				RunLinearAct(blk.Experts[e].W1, MoeIn.data(), cnt, MoeFf.data(), backend);
				GeluInplace(MoeFf.data(), cnt * h.DFf);
				RunLinearAct(blk.Experts[e].W2, MoeFf.data(), cnt, MoeOut.data(), backend);

				for (int32_t i = 0; i < cnt; ++i)
				{
					const int32_t t = expLatentIdx[e][i];
					const int32_t k = expSlotIdx[e][i];
					std::memcpy(ExpOutputs.data() + (static_cast<size_t>(t) * h.TopK + k) * D, MoeOut.data() + static_cast<size_t>(i) * D, static_cast<size_t>(D) * sizeof(int16_t));
				}
			}

			for (int32_t t = 0; t < L; ++t)
			{
				int16_t* pLatRow = Latents.data() + static_cast<size_t>(t) * D;

				if (h.TopK == 2u && backend == Phv2Backend::SSE2)
				{
					const int16_t w0Adj = static_cast<int16_t>(wQ15[t][0] - 16384);
					const int16_t w1Adj = static_cast<int16_t>(wQ15[t][1] - 16384);
					const __m128i vw0 = _mm_set1_epi16(w0Adj);
					const __m128i vw1 = _mm_set1_epi16(w1Adj);
					const __m128i ones = _mm_set1_epi32(1);
					const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
					const __m128i vmax = _mm_set1_epi16(Phv2ActMax);
					const int16_t* pE0 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 0u) * D;
					const int16_t* pE1 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 1u) * D;

					for (int32_t d = 0; d < D; d += 8)
					{
						const __m128i ve0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pE0 + d));
						const __m128i ve1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pE1 + d));
						const __m128i vlat = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pLatRow + d));

						const __m128i p0Lo16 = _mm_mullo_epi16(vw0, ve0);
						const __m128i p0Hi16 = _mm_mulhi_epi16(vw0, ve0);
						const __m128i e0Sgn = _mm_srai_epi16(ve0, 15);
						const __m128i t0Lo = _mm_add_epi32(_mm_unpacklo_epi16(p0Lo16, p0Hi16), _mm_slli_epi32(_mm_unpacklo_epi16(ve0, e0Sgn), 14));
						const __m128i t0Hi = _mm_add_epi32(_mm_unpackhi_epi16(p0Lo16, p0Hi16), _mm_slli_epi32(_mm_unpackhi_epi16(ve0, e0Sgn), 14));

						const __m128i p1Lo16 = _mm_mullo_epi16(vw1, ve1);
						const __m128i p1Hi16 = _mm_mulhi_epi16(vw1, ve1);
						const __m128i e1Sgn = _mm_srai_epi16(ve1, 15);
						const __m128i t1Lo = _mm_add_epi32(_mm_unpacklo_epi16(p1Lo16, p1Hi16), _mm_slli_epi32(_mm_unpacklo_epi16(ve1, e1Sgn), 14));
						const __m128i t1Hi = _mm_add_epi32(_mm_unpackhi_epi16(p1Lo16, p1Hi16), _mm_slli_epi32(_mm_unpackhi_epi16(ve1, e1Sgn), 14));

						__m128i sumLo = _mm_add_epi32(t0Lo, t1Lo);
						__m128i sumHi = _mm_add_epi32(t0Hi, t1Hi);
						sumLo = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(sumLo, 14), ones), 1);
						sumHi = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(sumHi, 14), ones), 1);
						const __m128i moe = _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(sumLo, sumHi)));
						const __m128i res = _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_add_epi16(vlat, moe)));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(pLatRow + d), res);
					}
				}
				else if (h.TopK == 2u)
				{
					const int32_t w0 = wQ15[t][0];
					const int32_t w1 = wQ15[t][1];
					const int16_t* pE0 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 0u) * D;
					const int16_t* pE1 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 1u) * D;

#pragma loop(no_vector)
					for (int32_t d = 0; d < D; ++d)
					{
						const int32_t acc = w0 * static_cast<int32_t>(pE0[d]) + w1 * static_cast<int32_t>(pE1[d]);
						const int16_t moeVal = ClampAct32(((acc >> 14) + 1) >> 1);
						pLatRow[d] = ClampAct32(static_cast<int32_t>(pLatRow[d]) + static_cast<int32_t>(moeVal));
					}
				}
				else
				{
#pragma loop(no_vector)
					for (int32_t d = 0; d < D; ++d)
					{
						int64_t acc = 0;

						for (int32_t k = 0; k < h.TopK; ++k)
						{
							const int16_t* pEOut = ExpOutputs.data() + (static_cast<size_t>(t) * h.TopK + k) * D;
							acc += __emul(wQ15[t][k], static_cast<int32_t>(pEOut[d]));
						}

						const int16_t moeVal = Phv2ClampAct(((acc >> 14) + 1) >> 1);
						pLatRow[d] = ClampAct32(static_cast<int32_t>(pLatRow[d]) + static_cast<int32_t>(moeVal));
					}
				}
			}
		}

		RmsNorm(Latents.data(), model.FinalNorm.data(), L, D, LatentsFinal.data(), backend);

		if (pOutLatentsFinalQ10)
			std::memcpy(pOutLatentsFinalQ10, LatentsFinal.data(), static_cast<size_t>(L) * D * sizeof(int16_t));

		RunLinearAct2(model.HeadWk, model.HeadWv, LatentsFinal.data(), L, KBuf.data(), VBuf.data(), backend);

		const int16_t* pCandStat = input.CandStaticPrecomputed;

		if (!pCandStat)
		{
			RunLinearAct(model.CandStaticProj, input.CandStatic, nCand, CandStatBuf.data(), backend);
			pCandStat = CandStatBuf.data();
		}

		RunLinearAct(model.CandDynProj, input.CandDyn, nCand, CandDynBuf.data(), backend);
		AddClampOut(pCandStat, CandDynBuf.data(), nCand * D, NormBufA.data(), backend);
		RmsNorm(NormBufA.data(), model.CandNorm.data(), nCand, D, CandNormBuf.data(), backend);
		MultiHeadAttention(CandNormBuf.data(), nCand, KBuf.data(), L, VBuf.data(), D, h.NHeads, model.InvSqrtDHead, CtxBuf.data(), backend);

		const int32_t featWidth = 3 * D;

		for (int32_t m = 0; m < nCand; ++m)
		{
			const int16_t* pCn = CandNormBuf.data() + static_cast<size_t>(m) * D;
			const int16_t* pCtx = CtxBuf.data() + static_cast<size_t>(m) * D;
			int16_t* pDst = ScoreFeatBuf.data() + static_cast<size_t>(m) * featWidth;
			int16_t* pDstCtxQ = pDst + D;
			int16_t* pDstBilin = pDst + 2 * D;

			std::memcpy(pDst, pCn, static_cast<size_t>(D) * sizeof(int16_t));
			AddClampOut(pCtx, pQEmb, D, pDstCtxQ, backend);

			if (backend == Phv2Backend::SSE2)
			{
				const __m128i ones = _mm_set1_epi32(1);
				const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
				const __m128i vmax = _mm_set1_epi16(Phv2ActMax);

				for (int32_t d = 0; d < D; d += 8)
				{
					const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pCn + d));
					const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pDstCtxQ + d));
					const __m128i lo16 = _mm_mullo_epi16(a, b);
					const __m128i hi16 = _mm_mulhi_epi16(a, b);
					__m128i pLo = _mm_unpacklo_epi16(lo16, hi16);
					__m128i pHi = _mm_unpackhi_epi16(lo16, hi16);
					pLo = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(pLo, 9), ones), 1);
					pHi = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(pHi, 9), ones), 1);
					const __m128i packed = _mm_packs_epi32(pLo, pHi);
					_mm_storeu_si128(reinterpret_cast<__m128i*>(pDstBilin + d), _mm_max_epi16(vmin, _mm_min_epi16(vmax, packed)));
				}
			}
			else
			{
#pragma loop(no_vector)
				for (int32_t d = 0; d < D; ++d)
				{
					const int64_t prod = static_cast<int64_t>(pCn[d]) * static_cast<int64_t>(pDstCtxQ[d]);
					pDstBilin[d] = Phv2ClampAct(Phv2RoundShift64(prod, 10));
				}
			}
		}

		RunLinearAct(model.ScoreFc1, ScoreFeatBuf.data(), nCand, ScoreHidBuf.data(), backend);
		GeluInplace(ScoreHidBuf.data(), nCand * h.DScoreHidden);
		RunLinearLogit(model.ScoreFc2, ScoreHidBuf.data(), nCand, ScoreOutBuf.data(), backend);

		for (int32_t m = 0; m < nCand; ++m)
			ans.ScoresQ16[static_cast<size_t>(m)] = ScoreOutBuf[static_cast<size_t>(m)];

		ComputeConfidenceQ16(ScoreOutBuf.data(), nCand, h.TemperatureInvQ16, ans.BestIndex, ans.ConfidenceQ16);
		ans.Err = Phv2Error::None;
		return ans;
	}

	Phv2TickAnswerV2 Phv2Workspace::RunTickV2(
		const Phv2Model& model,
		const Phv2TickInputV2& input,
		Phv2Backend backend,
		int16_t* pOutLatentsFinalQ10) noexcept
	{
		Phv2TickAnswerV2 ans {};
		ans.PrimLogitsQ16.fill(INT32_MIN);
		ans.NodeLogitsQ16.fill(INT32_MIN);
		ans.RoleLogitsQ16.fill(INT32_MIN);
		ans.FracLogitsQ16.fill(INT32_MIN);
		ans.PostureLogitsQ16.fill(INT32_MIN);
		ans.TacProbRoleQ30.fill(Phv2ProbOneQ30);

		if (!model.IsLoaded() || model.Head.Version != Phv2FormatVersionV2)
		{
			ans.Err = Phv2Error::NotLoaded;
			return ans;
		}

		const Phv2ModelHeader& h = model.Head;

		if (!input.SitIn || input.NumSeq < 0 || input.NumSeq > h.MaxSeqTokens)
		{
			ans.Err = Phv2Error::InvalidSequence;
			return ans;
		}

		if (input.NumSeq > 0 && (!input.SeqTokens || !input.SeqTypes))
		{
			ans.Err = Phv2Error::InvalidSequence;
			return ans;
		}

		int32_t mTotal = 0;

		for (int32_t q = 0; q < Phv2NumProdQueues; ++q)
		{
			const int32_t cnt = input.QueueCandCount[static_cast<size_t>(q)];

			if (cnt < 0 || cnt > h.MaxCandidates)
			{
				ans.Err = Phv2Error::InvalidCandidates;
				return ans;
			}

			mTotal += cnt;
		}

		if (mTotal > Phv2MaxTickCands)
		{
			ans.Err = Phv2Error::InvalidCandidates;
			return ans;
		}

		if (mTotal > 0 && (!input.CandDyn || (!input.CandStaticPrecomputed && !input.CandStatic)))
		{
			ans.Err = Phv2Error::InvalidCandidates;
			return ans;
		}

		if (!CheckActBounds(input.SitIn, h.DSitIn))
		{
			ans.Err = Phv2Error::InputBounds;
			return ans;
		}

		if (input.NumSeq > 0)
		{
			for (int32_t t = 0; t < input.NumSeq; ++t)
			{
				if (input.SeqTypes[t] >= h.NTokTypes)
				{
					ans.Err = Phv2Error::InvalidSequence;
					return ans;
				}
			}

			if (!CheckActBounds(input.SeqTokens, static_cast<size_t>(input.NumSeq) * h.DTokIn))
			{
				ans.Err = Phv2Error::InputBounds;
				return ans;
			}
		}

		if (mTotal > 0)
		{
			if (input.CandStaticPrecomputed)
			{
				if (!CheckActBounds(input.CandStaticPrecomputed, static_cast<size_t>(mTotal) * h.DModel))
				{
					ans.Err = Phv2Error::InputBounds;
					return ans;
				}
			}
			else if (!CheckActBounds(input.CandStatic, static_cast<size_t>(mTotal) * h.DCandStatic))
			{
				ans.Err = Phv2Error::InputBounds;
				return ans;
			}

			if (!CheckActBounds(input.CandDyn, static_cast<size_t>(mTotal) * h.DCandDyn))
			{
				ans.Err = Phv2Error::InputBounds;
				return ans;
			}
		}

		this->EnsureCapacity(model);

		const int32_t D = h.DModel;
		const int32_t L = h.NLatents;
		const int32_t nSeq = input.NumSeq;
		const int32_t nIn = 1 + nSeq;
		const bool useKeyMask = h.HasKeyMask();
		const uint8_t cmdQid = (Phv2CommanderQueueId < h.NQueues) ? Phv2CommanderQueueId : 0u;
		const int16_t* pCmdQEmb = model.QueueEmb.data() + static_cast<size_t>(cmdQid) * D;

		RunLinearAct(model.SitFc1, input.SitIn, 1, SitTmp.data(), backend);
		GeluInplace(SitTmp.data(), D);
		RunLinearAct(model.SitFc2, SitTmp.data(), 1, Tokens.data(), backend);
		AddClampInplace(Tokens.data(), pCmdQEmb, D, backend);

		int32_t validSeqIdx[Phv2MaxSeqTokens];
		int32_t nValidSeq = 0;

		if (nSeq > 0)
		{
			if (useKeyMask)
			{
				std::memset(Tokens.data() + D, 0, static_cast<size_t>(nSeq) * D * sizeof(int16_t));
				const int32_t dTok = h.DTokIn;

				for (int32_t t = 0; t < nSeq; ++t)
				{
					if (input.SeqTypes[t] != Phv2TokenTypeEmpty)
					{
						validSeqIdx[nValidSeq] = t;
						std::memcpy(
							ActiveTokIn.data() + static_cast<size_t>(nValidSeq) * dTok,
							input.SeqTokens + static_cast<size_t>(t) * dTok,
							static_cast<size_t>(dTok) * sizeof(int16_t));
						++nValidSeq;
					}
				}

				if (nValidSeq > 0)
				{
					RunLinearAct(model.TokProj, ActiveTokIn.data(), nValidSeq, TokProjTmp.data(), backend);

					for (int32_t vi = 0; vi < nValidSeq; ++vi)
					{
						const int32_t t = validSeqIdx[vi];
						const int16_t* pProjRow = TokProjTmp.data() + static_cast<size_t>(vi) * D;
						const int16_t* pPosRow = model.TokPosEmb.data() + static_cast<size_t>(t) * D;
						const int16_t* pTypRow = model.TokTypeEmb.data() + static_cast<size_t>(input.SeqTypes[t]) * D;
						int16_t* pDstRow = Tokens.data() + static_cast<size_t>(1 + t) * D;
						Add3ClampOut(pProjRow, pPosRow, pTypRow, D, pDstRow, backend);
					}
				}
			}
			else
			{
				RunLinearAct(model.TokProj, input.SeqTokens, nSeq, TokProjTmp.data(), backend);

				for (int32_t t = 0; t < nSeq; ++t)
				{
					const int16_t* pProjRow = TokProjTmp.data() + static_cast<size_t>(t) * D;
					const int16_t* pPosRow = model.TokPosEmb.data() + static_cast<size_t>(t) * D;
					const int16_t* pTypRow = model.TokTypeEmb.data() + static_cast<size_t>(input.SeqTypes[t]) * D;
					int16_t* pDstRow = Tokens.data() + static_cast<size_t>(1 + t) * D;
					Add3ClampOut(pProjRow, pPosRow, pTypRow, D, pDstRow, backend);
				}
			}
		}

		// Spatial graph pre-attention over active spatial node tokens
		const int32_t nG = std::min<int32_t>(static_cast<int32_t>(input.NodeCount), std::min<int32_t>(Phv2MaxSpatialNodes, nSeq));

		if (h.HasGraphRelBias() && nG > 0 && input.EdgeMatrix != nullptr)
		{
			const int32_t Dg = h.DGraph();
			int16_t* pNodeToks = Tokens.data() + D;
			RmsNorm(pNodeToks, model.GraphNorm.data(), nG, D, NormBufA.data(), backend);
			RunLinearAct3(model.GraphWq, model.GraphWk, model.GraphWv, NormBufA.data(), nG, QBuf.data(), KBuf.data(), VBuf.data(), backend);
			MultiHeadAttentionImpl<true>(
				QBuf.data(), nG, KBuf.data(), nG, VBuf.data(),
				Dg, h.NHeads, model.InvSqrtDHeadG,
				input.EdgeMatrix, model.GraphEdgeBias.data(),
				CtxBuf.data(), backend);
			RunLinearAct(model.GraphWo, CtxBuf.data(), nG, OutBuf.data(), backend);
			AddClampInplace(pNodeToks, OutBuf.data(), nG * D, backend);
		}

		const int16_t* pKvSrc = Tokens.data();
		int32_t nActive = nIn;

		if (useKeyMask)
		{
			std::memcpy(ActiveTokens.data(), Tokens.data(), static_cast<size_t>(D) * sizeof(int16_t));

			for (int32_t vi = 0; vi < nValidSeq; ++vi)
			{
				const int32_t t = validSeqIdx[vi];
				std::memcpy(
					ActiveTokens.data() + static_cast<size_t>(1 + vi) * D,
					Tokens.data() + static_cast<size_t>(1 + t) * D,
					static_cast<size_t>(D) * sizeof(int16_t));
			}

			pKvSrc = ActiveTokens.data();
			nActive = 1 + nValidSeq;
		}

		std::memcpy(Latents.data(), model.LatentsInit.data(), static_cast<size_t>(L) * D * sizeof(int16_t));
		RmsNorm(Latents.data(), model.PercQNorm.data(), L, D, NormBufA.data(), backend);
		RmsNorm(pKvSrc, model.PercKvNorm.data(), nActive, D, NormBufB.data(), backend);
		RunLinearAct(model.PercWq, NormBufA.data(), L, QBuf.data(), backend);
		RunLinearAct2(model.PercWk, model.PercWv, NormBufB.data(), nActive, KBuf.data(), VBuf.data(), backend);
		MultiHeadAttention(QBuf.data(), L, KBuf.data(), nActive, VBuf.data(), D, h.NHeads, model.InvSqrtDHead, CtxBuf.data(), backend);
		RunLinearAct(model.PercWo, CtxBuf.data(), L, OutBuf.data(), backend);
		AddClampInplace(Latents.data(), OutBuf.data(), L * D, backend);

		int32_t selected[Phv2MaxLatents][Phv2MaxTopK];
		int32_t wQ15[Phv2MaxLatents][Phv2MaxTopK];
		uint8_t expLatentIdx[Phv2MaxExperts][Phv2MaxLatents];
		uint8_t expSlotIdx[Phv2MaxExperts][Phv2MaxLatents];
		uint8_t expCount[Phv2MaxExperts];

		for (uint16_t l = 0u; l < h.NLayers; ++l)
		{
			const Phv2BackboneLayer& blk = model.Layers[l];

			RmsNorm(Latents.data(), blk.AttnNorm.data(), L, D, NormBufA.data(), backend);
			RunLinearAct3(blk.AttnWq, blk.AttnWk, blk.AttnWv, NormBufA.data(), L, QBuf.data(), KBuf.data(), VBuf.data(), backend);
			MultiHeadAttention(QBuf.data(), L, KBuf.data(), L, VBuf.data(), D, h.NHeads, model.InvSqrtDHead, CtxBuf.data(), backend);
			RunLinearAct(blk.AttnWo, CtxBuf.data(), L, OutBuf.data(), backend);
			AddClampInplace(Latents.data(), OutBuf.data(), L * D, backend);

			RmsNorm(Latents.data(), blk.FfnNorm.data(), L, D, NormBufA.data(), backend);
			RunLinearLogit(blk.MoeRouter, NormBufA.data(), L, RouterLogits.data(), backend);
			std::memset(expCount, 0, h.NExperts);

			for (int32_t t = 0; t < L; ++t)
			{
				const int32_t* pRLog = RouterLogits.data() + static_cast<size_t>(t) * h.NExperts;

				for (int32_t k = 0; k < h.TopK; ++k)
				{
					int32_t best = -1;

					for (int32_t e = 0; e < h.NExperts; ++e)
					{
						bool used = false;

						for (int32_t prev = 0; prev < k; ++prev)
						{
							if (selected[t][prev] == e)
							{
								used = true;
								break;
							}
						}

						if (used)
							continue;

						if (best == -1 || pRLog[e] > pRLog[best])
							best = e;
					}

					selected[t][k] = best;
					const uint8_t pos = expCount[best]++;
					expLatentIdx[best][pos] = static_cast<uint8_t>(t);
					expSlotIdx[best][pos] = static_cast<uint8_t>(k);
				}

				int64_t eVals[Phv2MaxTopK];
				int64_t sumE = 0;
				const int32_t top0Val = pRLog[selected[t][0]];

				for (int32_t k = 0; k < h.TopK; ++k)
				{
					int64_t gap = static_cast<int64_t>(top0Val) - static_cast<int64_t>(pRLog[selected[t][k]]);

					if (gap > 2097152)
						gap = 2097152;

					const int64_t ev = Phv2Exp2NegQ30(Phv2RoundShift64(gap * Phv2Log2eQ30, 30));
					eVals[k] = ev;
					sumE += ev;
				}

				for (int32_t k = 0; k < h.TopK; ++k)
					wQ15[t][k] = static_cast<int32_t>(RoundDivideU64(static_cast<uint64_t>(eVals[k]) << 15, static_cast<uint64_t>(sumE)));
			}

			for (int32_t e = 0; e < h.NExperts; ++e)
			{
				const int32_t cnt = expCount[e];

				if (cnt == 0)
					continue;

				for (int32_t i = 0; i < cnt; ++i)
				{
					const int32_t t = expLatentIdx[e][i];
					std::memcpy(MoeIn.data() + static_cast<size_t>(i) * D, NormBufA.data() + static_cast<size_t>(t) * D, static_cast<size_t>(D) * sizeof(int16_t));
				}

				RunLinearAct(blk.Experts[e].W1, MoeIn.data(), cnt, MoeFf.data(), backend);
				GeluInplace(MoeFf.data(), cnt * h.DFf);
				RunLinearAct(blk.Experts[e].W2, MoeFf.data(), cnt, MoeOut.data(), backend);

				for (int32_t i = 0; i < cnt; ++i)
				{
					const int32_t t = expLatentIdx[e][i];
					const int32_t k = expSlotIdx[e][i];
					std::memcpy(ExpOutputs.data() + (static_cast<size_t>(t) * h.TopK + k) * D, MoeOut.data() + static_cast<size_t>(i) * D, static_cast<size_t>(D) * sizeof(int16_t));
				}
			}

			for (int32_t t = 0; t < L; ++t)
			{
				int16_t* pLatRow = Latents.data() + static_cast<size_t>(t) * D;

				if (h.TopK == 2u && backend == Phv2Backend::SSE2)
				{
					const int16_t w0Adj = static_cast<int16_t>(wQ15[t][0] - 16384);
					const int16_t w1Adj = static_cast<int16_t>(wQ15[t][1] - 16384);
					const __m128i vw0 = _mm_set1_epi16(w0Adj);
					const __m128i vw1 = _mm_set1_epi16(w1Adj);
					const __m128i ones = _mm_set1_epi32(1);
					const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
					const __m128i vmax = _mm_set1_epi16(Phv2ActMax);
					const int16_t* pE0 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 0u) * D;
					const int16_t* pE1 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 1u) * D;

					for (int32_t d = 0; d < D; d += 8)
					{
						const __m128i ve0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pE0 + d));
						const __m128i ve1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pE1 + d));
						const __m128i vlat = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pLatRow + d));

						const __m128i p0Lo16 = _mm_mullo_epi16(vw0, ve0);
						const __m128i p0Hi16 = _mm_mulhi_epi16(vw0, ve0);
						const __m128i e0Sgn = _mm_srai_epi16(ve0, 15);
						const __m128i t0Lo = _mm_add_epi32(_mm_unpacklo_epi16(p0Lo16, p0Hi16), _mm_slli_epi32(_mm_unpacklo_epi16(ve0, e0Sgn), 14));
						const __m128i t0Hi = _mm_add_epi32(_mm_unpackhi_epi16(p0Lo16, p0Hi16), _mm_slli_epi32(_mm_unpackhi_epi16(ve0, e0Sgn), 14));

						const __m128i p1Lo16 = _mm_mullo_epi16(vw1, ve1);
						const __m128i p1Hi16 = _mm_mulhi_epi16(vw1, ve1);
						const __m128i e1Sgn = _mm_srai_epi16(ve1, 15);
						const __m128i t1Lo = _mm_add_epi32(_mm_unpacklo_epi16(p1Lo16, p1Hi16), _mm_slli_epi32(_mm_unpacklo_epi16(ve1, e1Sgn), 14));
						const __m128i t1Hi = _mm_add_epi32(_mm_unpackhi_epi16(p1Lo16, p1Hi16), _mm_slli_epi32(_mm_unpackhi_epi16(ve1, e1Sgn), 14));

						__m128i sumLo = _mm_add_epi32(t0Lo, t1Lo);
						__m128i sumHi = _mm_add_epi32(t0Hi, t1Hi);
						sumLo = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(sumLo, 14), ones), 1);
						sumHi = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(sumHi, 14), ones), 1);
						const __m128i moe = _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_packs_epi32(sumLo, sumHi)));
						const __m128i res = _mm_max_epi16(vmin, _mm_min_epi16(vmax, _mm_add_epi16(vlat, moe)));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(pLatRow + d), res);
					}
				}
				else if (h.TopK == 2u)
				{
					const int32_t w0 = wQ15[t][0];
					const int32_t w1 = wQ15[t][1];
					const int16_t* pE0 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 0u) * D;
					const int16_t* pE1 = ExpOutputs.data() + (static_cast<size_t>(t) * 2u + 1u) * D;

#pragma loop(no_vector)
					for (int32_t d = 0; d < D; ++d)
					{
						const int32_t acc = w0 * static_cast<int32_t>(pE0[d]) + w1 * static_cast<int32_t>(pE1[d]);
						const int16_t moeVal = ClampAct32(((acc >> 14) + 1) >> 1);
						pLatRow[d] = ClampAct32(static_cast<int32_t>(pLatRow[d]) + static_cast<int32_t>(moeVal));
					}
				}
				else
				{
#pragma loop(no_vector)
					for (int32_t d = 0; d < D; ++d)
					{
						int64_t acc = 0;

						for (int32_t k = 0; k < h.TopK; ++k)
						{
							const int16_t* pEOut = ExpOutputs.data() + (static_cast<size_t>(t) * h.TopK + k) * D;
							acc += __emul(wQ15[t][k], static_cast<int32_t>(pEOut[d]));
						}

						const int16_t moeVal = Phv2ClampAct(((acc >> 14) + 1) >> 1);
						pLatRow[d] = ClampAct32(static_cast<int32_t>(pLatRow[d]) + static_cast<int32_t>(moeVal));
					}
				}
			}
		}

		RmsNorm(Latents.data(), model.FinalNorm.data(), L, D, LatentsFinal.data(), backend);

		if (pOutLatentsFinalQ10)
			std::memcpy(pOutLatentsFinalQ10, LatentsFinal.data(), static_cast<size_t>(L) * D * sizeof(int16_t));

		// Joint 5-queue production scoring head
		ans.TotalCands = mTotal;

		if (mTotal > 0)
		{
			RunLinearAct2(model.HeadWk, model.HeadWv, LatentsFinal.data(), L, KBuf.data(), VBuf.data(), backend);

			const int16_t* pCandStat = input.CandStaticPrecomputed;

			if (!pCandStat)
			{
				RunLinearAct(model.CandStaticProj, input.CandStatic, mTotal, CandStatBuf.data(), backend);
				pCandStat = CandStatBuf.data();
			}

			RunLinearAct(model.CandDynProj, input.CandDyn, mTotal, CandDynBuf.data(), backend);
			AddClampOut(pCandStat, CandDynBuf.data(), mTotal * D, NormBufA.data(), backend);
			RmsNorm(NormBufA.data(), model.CandNorm.data(), mTotal, D, CandNormBuf.data(), backend);
			MultiHeadAttention(CandNormBuf.data(), mTotal, KBuf.data(), L, VBuf.data(), D, h.NHeads, model.InvSqrtDHead, CtxBuf.data(), backend);

			const int32_t featWidth = 3 * D;
			int32_t mCursor = 0;

			for (int32_t q = 0; q < Phv2NumProdQueues; ++q)
			{
				const int32_t cnt = input.QueueCandCount[static_cast<size_t>(q)];
				const int16_t* pQEmb = model.QueueEmb.data() + static_cast<size_t>(q) * D;

				for (int32_t k = 0; k < cnt; ++k, ++mCursor)
				{
					const int16_t* pCn = CandNormBuf.data() + static_cast<size_t>(mCursor) * D;
					const int16_t* pCtx = CtxBuf.data() + static_cast<size_t>(mCursor) * D;
					int16_t* pDst = ScoreFeatBuf.data() + static_cast<size_t>(mCursor) * featWidth;
					int16_t* pDstCtxQ = pDst + D;
					int16_t* pDstBilin = pDst + 2 * D;

					std::memcpy(pDst, pCn, static_cast<size_t>(D) * sizeof(int16_t));
					AddClampOut(pCtx, pQEmb, D, pDstCtxQ, backend);

					if (backend == Phv2Backend::SSE2)
					{
						const __m128i ones = _mm_set1_epi32(1);
						const __m128i vmin = _mm_set1_epi16(Phv2ActMin);
						const __m128i vmax = _mm_set1_epi16(Phv2ActMax);

						for (int32_t d = 0; d < D; d += 8)
						{
							const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pCn + d));
							const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pDstCtxQ + d));
							const __m128i lo16 = _mm_mullo_epi16(a, b);
							const __m128i hi16 = _mm_mulhi_epi16(a, b);
							__m128i pLo = _mm_unpacklo_epi16(lo16, hi16);
							__m128i pHi = _mm_unpackhi_epi16(lo16, hi16);
							pLo = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(pLo, 9), ones), 1);
							pHi = _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(pHi, 9), ones), 1);
							const __m128i packed = _mm_packs_epi32(pLo, pHi);
							_mm_storeu_si128(reinterpret_cast<__m128i*>(pDstBilin + d), _mm_max_epi16(vmin, _mm_min_epi16(vmax, packed)));
						}
					}
					else
					{
#pragma loop(no_vector)
						for (int32_t d = 0; d < D; ++d)
						{
							const int64_t prod = static_cast<int64_t>(pCn[d]) * static_cast<int64_t>(pDstCtxQ[d]);
							pDstBilin[d] = Phv2ClampAct(Phv2RoundShift64(prod, 10));
						}
					}
				}
			}

			RunLinearAct(model.ScoreFc1, ScoreFeatBuf.data(), mTotal, ScoreHidBuf.data(), backend);
			GeluInplace(ScoreHidBuf.data(), mTotal * h.DScoreHidden);
			RunLinearLogit(model.ScoreFc2, ScoreHidBuf.data(), mTotal, ScoreOutBuf.data(), backend);

			for (int32_t m = 0; m < mTotal; ++m)
				ans.ProdScoresQ16[static_cast<size_t>(m)] = ScoreOutBuf[static_cast<size_t>(m)];

			int32_t pos = 0;

			for (int32_t q = 0; q < Phv2NumProdQueues; ++q)
			{
				const int32_t cnt = input.QueueCandCount[static_cast<size_t>(q)];

				if (cnt <= 0)
					continue;

				const int32_t* pQScores = ScoreOutBuf.data() + pos;
				pos += cnt;

				int32_t dummyBest = 0;
				ComputeConfidenceQ16(pQScores, cnt, h.TemperatureInvQ16, dummyBest, ans.ProdConfQ16[static_cast<size_t>(q)]);

				const uint64_t fullMask = (cnt >= 64) ? ~0ULL : ((1ULL << static_cast<uint32_t>(cnt)) - 1ULL);
				const uint64_t key = Phv2RngKey(input.ExploreSeed, input.HouseIndex, input.EpisodeStep, static_cast<uint32_t>(10 + q));
				ans.ProdChosen[static_cast<size_t>(q)] = Phv2SampleCategoricalQ30(
					pQScores, fullMask, cnt, input.ExploreTempQ16, key, ans.ProdProbQ30[static_cast<size_t>(q)]);
			}
		}

		// Autoregressive 5-head tactical pointer policy
		if (h.HasTacticalHead() && input.RunTactical)
		{
			const bool pow2L = (L & (L - 1)) == 0;
			int log2L = 0;

			if (pow2L)
			{
				for (int32_t tmp = L; tmp > 1; tmp >>= 1)
					++log2L;
			}

#pragma loop(no_vector)
			for (int32_t d = 0; d < D; ++d)
			{
				int64_t sum = 0;

				for (int32_t t = 0; t < L; ++t)
					sum += static_cast<int64_t>(LatentsFinal[static_cast<size_t>(t) * D + d]);

				TacG[static_cast<size_t>(d)] = pow2L
					? Phv2ClampAct(Phv2RoundShift64(sum, log2L))
					: Phv2ClampAct(Phv2RoundDivide64(sum, L));
			}

			RunLinearLogit(model.TacPrimFc, TacG.data(), 1, ans.PrimLogitsQ16.data(), backend);
			const uint16_t effPrimMask = static_cast<uint16_t>((input.LegalPrimMask | 1u) & 0x0FFFu);
			ans.EffPrimMask = effPrimMask;
			ans.ActiveFactorMask |= (1u << 0);

			const int32_t chosenPrim = Phv2SampleCategoricalQ30(
				ans.PrimLogitsQ16.data(),
				static_cast<uint64_t>(effPrimMask),
				Phv2NumPrimitives,
				input.ExploreTempQ16,
				Phv2RngKey(input.ExploreSeed, input.HouseIndex, input.EpisodeStep, 0u),
				ans.TacProbPrimQ30);
			ans.TacPrim = static_cast<uint8_t>(chosenPrim);

			if (ans.TacPrim != 0u)
			{
				const int16_t* pPrimEmb = model.TacPrimEmb.data() + static_cast<size_t>(ans.TacPrim) * D;
				AddClampOut(TacG.data(), pPrimEmb, D, TacCtxP.data(), backend);
				RunLinearAct(model.TacNodeWq, TacCtxP.data(), 1, TacQ.data(), backend);

				if (nG > 0)
				{
					const int16_t* pNodeToks = Tokens.data() + D;
					RunLinearAct(model.TacNodeWk, pNodeToks, nG, TacK.data(), backend);
					const int32_t nodeBias = model.TacNodeBias[ans.TacPrim];

					for (int32_t n = 0; n < nG; ++n)
					{
						ans.NodeLogitsQ16[static_cast<size_t>(n)] = PointerDotQ16(
							TacQ.data(),
							TacK.data() + static_cast<size_t>(n) * D,
							D, model.InvSqrtDModel, nodeBias, backend);
					}
				}

				const uint32_t rawNodeMask = input.ResolveNodeMask
					? input.ResolveNodeMask(ans.TacPrim, input.MaskUser)
					: input.LegalNodeMask;
				const uint32_t validNodeBits = (nG <= 0) ? 0u : ((nG >= 32) ? 0xFFFFFFFFu : ((1u << static_cast<uint32_t>(nG)) - 1u));
				const uint32_t effNodeMask = rawNodeMask & validNodeBits;
				ans.EffNodeMask = effNodeMask;

				if (effNodeMask != 0u)
				{
					ans.ActiveFactorMask |= (1u << 1);
					const int32_t chosenNode = Phv2SampleCategoricalQ30(
						ans.NodeLogitsQ16.data(),
						static_cast<uint64_t>(effNodeMask),
						Phv2MaxSpatialNodes,
						input.ExploreTempQ16,
						Phv2RngKey(input.ExploreSeed, input.HouseIndex, input.EpisodeStep, 1u),
						ans.TacProbNodeQ30);
					ans.TacNode = static_cast<uint8_t>(chosenNode);

					std::memcpy(TacFeatPn.data(), TacCtxP.data(), static_cast<size_t>(D) * sizeof(int16_t));
					std::memcpy(
						TacFeatPn.data() + D,
						Tokens.data() + static_cast<size_t>(1 + ans.TacNode) * D,
						static_cast<size_t>(D) * sizeof(int16_t));
					RunLinearAct(model.TacSubFc1, TacFeatPn.data(), 1, TacCtxPn.data(), backend);
					GeluInplace(TacCtxPn.data(), D);

					RunLinearAct(model.TacRoleWq, TacCtxPn.data(), 1, TacQ.data(), backend);
					std::memset(TacRoleIn.data(), 0, static_cast<size_t>(Phv2NumForceRoles) * D * sizeof(int16_t));
					const int32_t nRolesAvail = std::min<int32_t>(Phv2NumForceRoles, std::max<int32_t>(0, nSeq - Phv2MaxSpatialNodes));

					if (nRolesAvail > 0)
					{
						std::memcpy(
							TacRoleIn.data(),
							Tokens.data() + static_cast<size_t>(1 + Phv2MaxSpatialNodes) * D,
							static_cast<size_t>(nRolesAvail) * D * sizeof(int16_t));
					}

					RunLinearAct(model.TacRoleWk, TacRoleIn.data(), Phv2NumForceRoles, TacK.data(), backend);

					for (int32_t r = 0; r < Phv2NumForceRoles; ++r)
					{
						ans.RoleLogitsQ16[static_cast<size_t>(r)] = PointerDotQ16(
							TacQ.data(),
							TacK.data() + static_cast<size_t>(r) * D,
							D, model.InvSqrtDModel, model.TacRoleBias[static_cast<size_t>(r)], backend);
					}

					uint16_t rawRoleMask = input.LegalRoleMask;
					uint8_t rawFracMask = input.LegalFracMask;
					uint8_t rawPostureMask = input.LegalPostureMask;
					bool unitReq = input.UnitRequired;

					if (input.ResolveSubMasks)
					{
						input.ResolveSubMasks(
							ans.TacPrim, ans.TacNode,
							rawRoleMask, rawFracMask, rawPostureMask, unitReq,
							input.MaskUser);
					}

					const uint16_t effRoleMask = static_cast<uint16_t>(rawRoleMask & 0x3FFFu);
					ans.EffRoleMask = effRoleMask;

					int32_t legalCnt = 0;
					int32_t bestR = -1;

					for (int32_t r = 0; r < Phv2NumForceRoles; ++r)
					{
						if (!((effRoleMask >> static_cast<uint32_t>(r)) & 1u))
							continue;

						++legalCnt;

						if (bestR == -1 || ans.RoleLogitsQ16[static_cast<size_t>(r)] > ans.RoleLogitsQ16[static_cast<size_t>(bestR)])
							bestR = r;
					}

					if (effRoleMask != 0u && !(unitReq && legalCnt == 1))
						ans.ActiveFactorMask |= (1u << 2);

					if (input.ExploreTempQ16 > 0)
					{
						if (effRoleMask == 0u)
						{
							ans.TacProbRoleQ30.fill(Phv2ProbOneQ30);
							ans.TacRoleMask = 0u;
						}
						else if (unitReq && legalCnt == 1)
						{
							ans.TacProbRoleQ30.fill(Phv2ProbOneQ30);
							ans.TacRoleMask = effRoleMask;
						}
						else if (unitReq && legalCnt >= 2)
						{
							std::array<uint64_t, Phv2NumForceRoles> pOneArr {};

							for (int32_t r = 0; r < Phv2NumForceRoles; ++r)
							{
								if (!((effRoleMask >> static_cast<uint32_t>(r)) & 1u))
									continue;

								const int64_t z = Phv2ScaleLogitByTempQ16(ans.RoleLogitsQ16[static_cast<size_t>(r)], input.ExploreTempQ16);
								int64_t a = (z < 0) ? -z : z;

								if (a > 2097152LL)
									a = 2097152LL;

								const uint64_t ev = static_cast<uint64_t>(Phv2Exp2NegQ30(Phv2RoundShift64(a * Phv2Log2eQ30, 30)));
								const uint64_t den = (1ULL << 30) + ev;
								const uint64_t num = (z >= 0) ? (1ULL << 60) : (ev << 30);
								uint64_t pOne = RoundDivideU64(num, den);

								if (pOne < 1ULL)
									pOne = 1ULL;

								if (pOne > static_cast<uint64_t>(Phv2ProbOneQ30 - 1))
									pOne = static_cast<uint64_t>(Phv2ProbOneQ30 - 1);

								pOneArr[static_cast<size_t>(r)] = pOne;
							}

							uint16_t rm = 0u;

							for (uint32_t attempt = 0u; attempt < 16u; ++attempt)
							{
								rm = 0u;

								for (int32_t r = 0; r < Phv2NumForceRoles; ++r)
								{
									if (!((effRoleMask >> static_cast<uint32_t>(r)) & 1u))
										continue;

									const uint64_t u30 = Phv2SplitMix64(Phv2RngKey(
										input.ExploreSeed, input.HouseIndex, input.EpisodeStep,
										static_cast<uint32_t>(100u + attempt * 16u + static_cast<uint32_t>(r)))) & 0x3FFFFFFFULL;

									if (u30 < pOneArr[static_cast<size_t>(r)])
										rm = static_cast<uint16_t>(rm | (1u << static_cast<uint32_t>(r)));
								}

								if (rm != 0u)
									break;
							}

							if (rm == 0u && bestR != -1)
								rm = static_cast<uint16_t>(1u << static_cast<uint32_t>(bestR));

							ans.TacRoleMask = rm;

							for (int32_t r = 0; r < Phv2NumForceRoles; ++r)
							{
								if (!((effRoleMask >> static_cast<uint32_t>(r)) & 1u))
								{
									ans.TacProbRoleQ30[static_cast<size_t>(r)] = Phv2ProbOneQ30;
									continue;
								}

								const bool bit = ((rm >> static_cast<uint32_t>(r)) & 1u) != 0u;
								ans.TacProbRoleQ30[static_cast<size_t>(r)] = bit
									? static_cast<int32_t>(pOneArr[static_cast<size_t>(r)])
									: static_cast<int32_t>(static_cast<uint64_t>(Phv2ProbOneQ30) - pOneArr[static_cast<size_t>(r)]);
							}
						}
						else
						{
							uint16_t rm = 0u;

							for (int32_t r = 0; r < Phv2NumForceRoles; ++r)
							{
								if (!((effRoleMask >> static_cast<uint32_t>(r)) & 1u))
								{
									ans.TacProbRoleQ30[static_cast<size_t>(r)] = Phv2ProbOneQ30;
									continue;
								}

								const int64_t z = Phv2ScaleLogitByTempQ16(ans.RoleLogitsQ16[static_cast<size_t>(r)], input.ExploreTempQ16);
								int64_t a = (z < 0) ? -z : z;

								if (a > 2097152LL)
									a = 2097152LL;

								const uint64_t ev = static_cast<uint64_t>(Phv2Exp2NegQ30(Phv2RoundShift64(a * Phv2Log2eQ30, 30)));
								const uint64_t den = (1ULL << 30) + ev;
								const uint64_t num = (z >= 0) ? (1ULL << 60) : (ev << 30);
								uint64_t pOne = RoundDivideU64(num, den);

								if (pOne < 1ULL)
									pOne = 1ULL;

								if (pOne > static_cast<uint64_t>(Phv2ProbOneQ30 - 1))
									pOne = static_cast<uint64_t>(Phv2ProbOneQ30 - 1);

								const uint64_t u30 = Phv2SplitMix64(Phv2RngKey(input.ExploreSeed, input.HouseIndex, input.EpisodeStep, static_cast<uint32_t>(100 + r))) & 0x3FFFFFFFULL;
								const bool bit = (u30 < pOne);

								if (bit)
									rm = static_cast<uint16_t>(rm | (1u << static_cast<uint32_t>(r)));

								ans.TacProbRoleQ30[static_cast<size_t>(r)] = bit
									? static_cast<int32_t>(pOne)
									: static_cast<int32_t>(static_cast<uint64_t>(Phv2ProbOneQ30) - pOne);
							}

							ans.TacRoleMask = rm;
						}
					}
					else
					{
						uint16_t rm = 0u;

						for (int32_t r = 0; r < Phv2NumForceRoles; ++r)
						{
							if (!((effRoleMask >> static_cast<uint32_t>(r)) & 1u))
								continue;

							if (ans.RoleLogitsQ16[static_cast<size_t>(r)] > 0)
								rm = static_cast<uint16_t>(rm | (1u << static_cast<uint32_t>(r)));
						}

						if (rm == 0u && unitReq && bestR != -1)
							rm = static_cast<uint16_t>(1u << static_cast<uint32_t>(bestR));

						ans.TacRoleMask = rm;
					}

					RunLinearLogit(model.TacFracFc, TacCtxPn.data(), 1, ans.FracLogitsQ16.data(), backend);
					RunLinearLogit(model.TacPostureFc, TacCtxPn.data(), 1, ans.PostureLogitsQ16.data(), backend);

					const uint8_t effFracMask = (rawFracMask & 0x0Fu) ? static_cast<uint8_t>(rawFracMask & 0x0Fu) : 0x01u;
					const uint8_t effPostureMask = (rawPostureMask & 0x0Fu) ? static_cast<uint8_t>(rawPostureMask & 0x0Fu) : 0x01u;
					ans.EffFracMask = effFracMask;
					ans.EffPostureMask = effPostureMask;
					ans.ActiveFactorMask |= (1u << 3) | (1u << 4);

					ans.TacFrac = static_cast<uint8_t>(Phv2SampleCategoricalQ30(
						ans.FracLogitsQ16.data(),
						static_cast<uint64_t>(effFracMask),
						Phv2NumForceFracs,
						input.ExploreTempQ16,
						Phv2RngKey(input.ExploreSeed, input.HouseIndex, input.EpisodeStep, 2u),
						ans.TacProbFracQ30));

					ans.TacPosture = static_cast<uint8_t>(Phv2SampleCategoricalQ30(
						ans.PostureLogitsQ16.data(),
						static_cast<uint64_t>(effPostureMask),
						Phv2NumPostures,
						input.ExploreTempQ16,
						Phv2RngKey(input.ExploreSeed, input.HouseIndex, input.EpisodeStep, 3u),
						ans.TacProbPostureQ30));
				}
			}
		}

		ans.Err = Phv2Error::None;
		return ans;
	}

	const char* Phv2RefusalName(Phv2Refusal r) noexcept
	{
		switch (r)
		{
		case Phv2Refusal::None: return "None";
		case Phv2Refusal::Unreadable: return "Unreadable";
		case Phv2Refusal::Magic: return "Magic";
		case Phv2Refusal::SizeMismatch: return "SizeMismatch";
		case Phv2Refusal::HashMismatch: return "HashMismatch";
		case Phv2Refusal::ReservedNonZero: return "ReservedNonZero";
		case Phv2Refusal::Dimensions: return "Dimensions";
		case Phv2Refusal::Calibration: return "Calibration";
		case Phv2Refusal::TruncatedOrExtra: return "TruncatedOrExtra";
		case Phv2Refusal::WeightBounds: return "WeightBounds";
		case Phv2Refusal::SchemaMismatch: return "SchemaMismatch";
		default: return "Unknown";
		}
	}

	const char* Phv2ErrorName(Phv2Error e) noexcept
	{
		switch (e)
		{
		case Phv2Error::None: return "None";
		case Phv2Error::NotLoaded: return "NotLoaded";
		case Phv2Error::InvalidQueue: return "InvalidQueue";
		case Phv2Error::InvalidSequence: return "InvalidSequence";
		case Phv2Error::InvalidCandidates: return "InvalidCandidates";
		case Phv2Error::InputBounds: return "InputBounds";
		default: return "Unknown";
		}
	}

	bool LoadPolicySlotModel(
		int policySlot,
		const uint8_t* pBytes,
		size_t size,
		uint8_t& outRefusalCode,
		uint64_t expectedSchemaHash,
		uint64_t expectedRulesSignature) noexcept
	{
		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots)
		{
			outRefusalCode = static_cast<uint8_t>(Phv2Refusal::Unreadable);
			return false;
		}

		const Phv2Refusal ref = PolicySlotModels[policySlot].Load(pBytes, size, expectedSchemaHash, expectedRulesSignature);
		outRefusalCode = static_cast<uint8_t>(ref);

		if (ref != Phv2Refusal::None)
			return false;

		SharedWorkspace.Reserve(PolicySlotModels[policySlot]);
		return true;
	}

	void UnloadPolicySlotModel(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots)
			return;

		PolicySlotModels[policySlot].Clear();
	}

	void UnloadAllPolicySlotModels() noexcept
	{
		for (int i = 0; i < Phv2NumPolicySlots; ++i)
			PolicySlotModels[i].Clear();
	}

	bool IsPolicySlotModelLoaded(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots)
			return false;

		return PolicySlotModels[policySlot].IsLoaded();
	}

	const Phv2Model* GetPolicySlotModel(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots)
			return nullptr;

		if (!PolicySlotModels[policySlot].IsLoaded())
			return nullptr;

		return &PolicySlotModels[policySlot];
	}

	Phv2Workspace& GetSharedInferenceWorkspace() noexcept
	{
		return SharedWorkspace;
	}

	Phv2Error PrecomputePolicySlotStatic(
		int policySlot,
		const int16_t* pCandStatic,
		int32_t numTypes,
		int16_t* pOutEmb) noexcept
	{
		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots)
			return Phv2Error::NotLoaded;

		return SharedWorkspace.PrecomputeCandidateStatic(
			PolicySlotModels[policySlot], pCandStatic, numTypes, pOutEmb, Phv2Backend::SSE2);
	}

	Phv2TickAnswerV2 RunPolicySlotTickV2(
		int policySlot,
		const Phv2TickInputV2& input,
		Phv2Backend backend,
		int16_t* pOutLatentsQ10) noexcept
	{
		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots)
		{
			Phv2TickAnswerV2 errAns {};
			errAns.Err = Phv2Error::NotLoaded;
			return errAns;
		}

		return SharedWorkspace.RunTickV2(PolicySlotModels[policySlot], input, backend, pOutLatentsQ10);
	}
}
