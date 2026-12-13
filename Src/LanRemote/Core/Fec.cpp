#include <LanRemote/Core/Fec.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#include <intrin.h>
#define LR_FEC_X86_SIMD 1
#elif (defined(__x86_64__) || defined(__i386__)) && defined(__SSSE3__)
#include <immintrin.h>
#define LR_FEC_X86_SIMD 1
#else
#define LR_FEC_X86_SIMD 0
#endif

namespace lr
{
    namespace
    {
        enum class SimdKind : std::uint8_t
        {
            Scalar,
            Ssse3,
            Avx2
        };

        auto DetectSimd() noexcept
            -> SimdKind
        {
#if LR_FEC_X86_SIMD && defined(_MSC_VER)
            int Info[4]{};
            __cpuid(Info, 0);
            const int MaxLeaf = Info[0];
            if (MaxLeaf >= 7)
            {
                int Leaf1[4]{};
                int Leaf7[4]{};
                __cpuid(Leaf1, 1);
                __cpuidex(Leaf7, 7, 0);
                const bool HasOsXsave = (Leaf1[2] & (1 << 27)) != 0;
                const bool HasAvx2Bit = (Leaf7[1] & (1 << 5)) != 0;
                if (HasOsXsave && HasAvx2Bit)
                {
                    const auto Xcr0 = _xgetbv(0);
                    if ((Xcr0 & 0x6u) == 0x6u)
                    {
                        return SimdKind::Avx2;
                    }
                }
                if ((Leaf1[2] & (1 << 9)) != 0)
                {
                    return SimdKind::Ssse3;
                }
            }
            return SimdKind::Scalar;
#elif LR_FEC_X86_SIMD && defined(__AVX2__)
            return SimdKind::Avx2;
#elif LR_FEC_X86_SIMD && defined(__SSSE3__)
            return SimdKind::Ssse3;
#else
            return SimdKind::Scalar;
#endif
        }

        auto ActiveSimd() noexcept
            -> SimdKind
        {
            static const SimdKind Kind = DetectSimd();
            return Kind;
        }

        /** @brief GF(2^8) 预计算表与 4-bit 拆分 SIMD 查找表（共 8 KiB，常驻 L1d 缓存）。 */
        struct GaloisTables
        {
            std::array<std::uint8_t, 512> Exp{};
            std::array<std::uint8_t, 256> Log{};
            std::array<std::uint8_t, 256> Inv{};
            alignas(32) std::array<std::array<std::uint8_t, 16>, 256> Low{};
            alignas(32) std::array<std::array<std::uint8_t, 16>, 256> High{};
            std::array<std::array<std::uint8_t, 256>, 256> Mul{};

            GaloisTables()
            {
                std::uint16_t Value = 1;
                for (std::size_t I = 0; I < 255; ++I)
                {
                    Exp[I] = static_cast<std::uint8_t>(Value);
                    Exp[I + 255] = static_cast<std::uint8_t>(Value);
                    Log[Value] = static_cast<std::uint8_t>(I);
                    Value <<= 1;
                    if (Value & 0x100u)
                    {
                        Value ^= 0x11Du;
                    }
                }
                Exp[510] = Exp[0];
                Exp[511] = Exp[1];
                for (std::size_t A = 1; A < 256; ++A)
                {
                    Inv[A] = Exp[255 - Log[A]];
                    for (std::size_t B = 1; B < 256; ++B)
                    {
                        Mul[A][B] = Exp[Log[A] + Log[B]];
                    }
                    for (std::size_t Nibble = 0; Nibble < 16; ++Nibble)
                    {
                        Low[A][Nibble] = Mul[A][Nibble];
                        High[A][Nibble] = Mul[A][Nibble << 4];
                    }
                }
            }
        };

        auto Tables() noexcept
            -> const GaloisTables&
        {
            static const GaloisTables Instance;
            return Instance;
        }

#if LR_FEC_X86_SIMD
        /** @brief AVX2 256-bit 向量化纯 XOR（32 字节/迭代，64 字节双路展开）。 */
        auto XorSliceAvx2(std::uint8_t* Out, const std::uint8_t* In, std::size_t Length) noexcept
            -> std::size_t
        {
            std::size_t I = 0;
            for (; I + 64 <= Length; I += 64)
            {
                const __m256i A0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Out + I));
                const __m256i B0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(In + I));
                const __m256i A1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Out + I + 32));
                const __m256i B1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(In + I + 32));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(Out + I), _mm256_xor_si256(A0, B0));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(Out + I + 32), _mm256_xor_si256(A1, B1));
            }
            for (; I + 32 <= Length; I += 32)
            {
                const __m256i A = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Out + I));
                const __m256i B = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(In + I));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(Out + I), _mm256_xor_si256(A, B));
            }
            return I;
        }

        /** @brief AVX2 vpshufb 4-bit 拆分查表 GF(2^8) 乘加（64 字节双路展开，逼近 L1/L2 内存带宽上限）。 */
        auto MulAddSliceAvx2(std::uint8_t* Out, const std::uint8_t* In, std::size_t Length,
            const std::uint8_t* Low16, const std::uint8_t* High16) noexcept
            -> std::size_t
        {
            const __m128i Lo128 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(Low16));
            const __m128i Hi128 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(High16));
            const __m256i LowTable = _mm256_broadcastsi128_si256(Lo128);
            const __m256i HighTable = _mm256_broadcastsi128_si256(Hi128);
            const __m256i Mask = _mm256_set1_epi8(0x0F);

            std::size_t I = 0;
            for (; I + 64 <= Length; I += 64)
            {
                const __m256i V0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(In + I));
                const __m256i V1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(In + I + 32));
                const __m256i D0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Out + I));
                const __m256i D1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Out + I + 32));

                const __m256i L0 = _mm256_and_si256(V0, Mask);
                const __m256i H0 = _mm256_and_si256(_mm256_srli_epi16(V0, 4), Mask);
                const __m256i P0 =
                    _mm256_xor_si256(_mm256_shuffle_epi8(LowTable, L0), _mm256_shuffle_epi8(HighTable, H0));

                const __m256i L1 = _mm256_and_si256(V1, Mask);
                const __m256i H1 = _mm256_and_si256(_mm256_srli_epi16(V1, 4), Mask);
                const __m256i P1 =
                    _mm256_xor_si256(_mm256_shuffle_epi8(LowTable, L1), _mm256_shuffle_epi8(HighTable, H1));

                _mm256_storeu_si256(reinterpret_cast<__m256i*>(Out + I), _mm256_xor_si256(D0, P0));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(Out + I + 32), _mm256_xor_si256(D1, P1));
            }
            for (; I + 32 <= Length; I += 32)
            {
                const __m256i V = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(In + I));
                const __m256i D = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(Out + I));
                const __m256i L = _mm256_and_si256(V, Mask);
                const __m256i H = _mm256_and_si256(_mm256_srli_epi16(V, 4), Mask);
                const __m256i P =
                    _mm256_xor_si256(_mm256_shuffle_epi8(LowTable, L), _mm256_shuffle_epi8(HighTable, H));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(Out + I), _mm256_xor_si256(D, P));
            }
            return I;
        }

        /** @brief SSSE3 128-bit pshufb GF(2^8) 乘加回退路径。 */
        auto MulAddSliceSsse3(std::uint8_t* Out, const std::uint8_t* In, std::size_t Length,
            const std::uint8_t* Low16, const std::uint8_t* High16) noexcept
            -> std::size_t
        {
            const __m128i LowTable = _mm_loadu_si128(reinterpret_cast<const __m128i*>(Low16));
            const __m128i HighTable = _mm_loadu_si128(reinterpret_cast<const __m128i*>(High16));
            const __m128i Mask = _mm_set1_epi8(0x0F);

            std::size_t I = 0;
            for (; I + 16 <= Length; I += 16)
            {
                const __m128i V = _mm_loadu_si128(reinterpret_cast<const __m128i*>(In + I));
                const __m128i D = _mm_loadu_si128(reinterpret_cast<const __m128i*>(Out + I));
                const __m128i L = _mm_and_si128(V, Mask);
                const __m128i H = _mm_and_si128(_mm_srli_epi16(V, 4), Mask);
                const __m128i P =
                    _mm_xor_si128(_mm_shuffle_epi8(LowTable, L), _mm_shuffle_epi8(HighTable, H));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(Out + I), _mm_xor_si128(D, P));
            }
            return I;
        }
#endif

        /** @brief 计算 Dst[i] ^= Coeff * Src[i]，按运行时 SIMD 能力自动派发 AVX2 / SSSE3 / Scalar。 */
        auto MulAddSlice(std::span<std::uint8_t> Dst, std::span<const std::uint8_t> Src,
            std::uint8_t Coeff) noexcept
            -> void
        {
            if (Coeff == 0)
            {
                return;
            }
            const auto Length = Dst.size();
            auto* Out = Dst.data();
            const auto* In = Src.data();
            const auto Simd = ActiveSimd();

            if (Coeff == 1)
            {
                std::size_t I = 0;
#if LR_FEC_X86_SIMD
                if (Simd == SimdKind::Avx2 && Length >= 32)
                {
                    I = XorSliceAvx2(Out, In, Length);
                }
#endif
                for (; I + 8 <= Length; I += 8)
                {
                    std::uint64_t A = 0;
                    std::uint64_t B = 0;
                    std::memcpy(&A, Out + I, 8);
                    std::memcpy(&B, In + I, 8);
                    A ^= B;
                    std::memcpy(Out + I, &A, 8);
                }
                for (; I < Length; ++I)
                {
                    Out[I] ^= In[I];
                }
                return;
            }

            const auto& Gf = Tables();
            std::size_t I = 0;
#if LR_FEC_X86_SIMD
            if (Simd == SimdKind::Avx2 && Length >= 32)
            {
                I = MulAddSliceAvx2(Out, In, Length, Gf.Low[Coeff].data(), Gf.High[Coeff].data());
            }
            else if (Simd == SimdKind::Ssse3 && Length >= 16)
            {
                I = MulAddSliceSsse3(Out, In, Length, Gf.Low[Coeff].data(), Gf.High[Coeff].data());
            }
#endif
            const auto& Row = Gf.Mul[Coeff];
            for (; I + 4 <= Length; I += 4)
            {
                Out[I] ^= Row[In[I]];
                Out[I + 1] ^= Row[In[I + 1]];
                Out[I + 2] ^= Row[In[I + 2]];
                Out[I + 3] ^= Row[In[I + 3]];
            }
            for (; I < Length; ++I)
            {
                Out[I] ^= Row[In[I]];
            }
        }

        /** @brief 在 GF(2^8) 上对 N x N 矩阵原地做高斯-约旦求逆（全栈小数组，零堆分配）。 */
        auto InvertMatrix(std::span<std::uint8_t> Matrix, std::size_t N) noexcept
            -> bool
        {
            const auto& Gf = Tables();
            std::array<std::uint8_t, ReedSolomonFec::MaxDataShards * ReedSolomonFec::MaxDataShards>
                Identity{};
            for (std::size_t I = 0; I < N; ++I)
            {
                Identity[I * N + I] = 1;
            }
            for (std::size_t Col = 0; Col < N; ++Col)
            {
                std::size_t Pivot = Col;
                while (Pivot < N && Matrix[Pivot * N + Col] == 0)
                {
                    ++Pivot;
                }
                if (Pivot == N)
                {
                    return false;
                }
                if (Pivot != Col)
                {
                    for (std::size_t K = 0; K < N; ++K)
                    {
                        std::swap(Matrix[Col * N + K], Matrix[Pivot * N + K]);
                        std::swap(Identity[Col * N + K], Identity[Pivot * N + K]);
                    }
                }
                const auto Scale = Gf.Inv[Matrix[Col * N + Col]];
                if (Scale != 1)
                {
                    const auto& ScaleRow = Gf.Mul[Scale];
                    for (std::size_t K = 0; K < N; ++K)
                    {
                        Matrix[Col * N + K] = ScaleRow[Matrix[Col * N + K]];
                        Identity[Col * N + K] = ScaleRow[Identity[Col * N + K]];
                    }
                }
                for (std::size_t Row = 0; Row < N; ++Row)
                {
                    if (Row == Col)
                    {
                        continue;
                    }
                    const auto Factor = Matrix[Row * N + Col];
                    if (Factor == 0)
                    {
                        continue;
                    }
                    const auto& FactorRow = Gf.Mul[Factor];
                    for (std::size_t K = 0; K < N; ++K)
                    {
                        Matrix[Row * N + K] ^= FactorRow[Matrix[Col * N + K]];
                        Identity[Row * N + K] ^= FactorRow[Identity[Col * N + K]];
                    }
                }
            }
            std::memcpy(Matrix.data(), Identity.data(), N * N);
            return true;
        }
    } // namespace

    ReedSolomonFec::ReedSolomonFec(std::size_t DataShards, std::size_t ParityShards)
        : DataShards_(DataShards), ParityShards_(ParityShards), Matrix_(DataShards * ParityShards, 0)
    {
        if (DataShards_ == 0 || DataShards_ > MaxDataShards || ParityShards_ == 0 ||
            ParityShards_ > MaxParityShards || DataShards_ + ParityShards_ > 255)
        {
            throw std::invalid_argument("invalid Reed-Solomon shard dimensions");
        }
        const auto& Gf = Tables();
        // 柯西矩阵 C[r][c] = 1 / (x_r ^ y_c)，任意子方阵在 GF(2^8) 上必然满秩可逆。
        for (std::size_t R = 0; R < ParityShards_; ++R)
        {
            const auto X = static_cast<std::uint8_t>(DataShards_ + R);
            for (std::size_t C = 0; C < DataShards_; ++C)
            {
                const auto Y = static_cast<std::uint8_t>(C);
                Matrix_[R * DataShards_ + C] = Gf.Inv[static_cast<std::uint8_t>(X ^ Y)];
            }
        }
    }

    auto ReedSolomonFec::ActiveSimdBackend() noexcept
        -> const char*
    {
        switch (ActiveSimd())
        {
        case SimdKind::Avx2:
            return "AVX2";
        case SimdKind::Ssse3:
            return "SSSE3";
        case SimdKind::Scalar:
            return "Scalar";
        }
        return "Scalar";
    }

    auto ReedSolomonFec::Cached(std::size_t DataShards, std::size_t ParityShards)
        -> const ReedSolomonFec&
    {
        if (DataShards == 0 || DataShards > MaxDataShards || ParityShards == 0 ||
            ParityShards > MaxParityShards || DataShards + ParityShards > 255)
        {
            throw std::invalid_argument("invalid Reed-Solomon shard dimensions");
        }
        static std::mutex CacheMutex;
        static std::array<std::unique_ptr<ReedSolomonFec>, (MaxDataShards + 1) * (MaxParityShards + 1)>
            Storage;
        static std::array<std::atomic<const ReedSolomonFec*>, (MaxDataShards + 1) * (MaxParityShards + 1)>
            FastLookup{};
        const std::size_t Key = DataShards * (MaxParityShards + 1) + ParityShards;
        if (const auto* Hit = FastLookup[Key].load(std::memory_order_acquire))
        {
            return *Hit;
        }
        std::scoped_lock Lock(CacheMutex);
        auto& Slot = Storage[Key];
        if (!Slot)
        {
            Slot = std::make_unique<ReedSolomonFec>(DataShards, ParityShards);
            FastLookup[Key].store(Slot.get(), std::memory_order_release);
        }
        return *Slot;
    }

    auto ReedSolomonFec::Encode(std::span<const std::span<const std::uint8_t>> Data,
        std::span<const std::span<std::uint8_t>> Parity) const
        -> bool
    {
        if (Data.size() != DataShards_ || Parity.size() != ParityShards_)
        {
            return false;
        }
        const auto ShardSize = Data[0].size();
        for (const auto& Slice : Data)
        {
            if (Slice.size() != ShardSize)
            {
                return false;
            }
        }
        for (const auto& Slice : Parity)
        {
            if (Slice.size() != ShardSize)
            {
                return false;
            }
        }
        for (std::size_t R = 0; R < ParityShards_; ++R)
        {
            std::memset(Parity[R].data(), 0, ShardSize);
            const auto* RowCoeffs = Matrix_.data() + R * DataShards_;
            for (std::size_t C = 0; C < DataShards_; ++C)
            {
                MulAddSlice(Parity[R], Data[C], RowCoeffs[C]);
            }
        }
        return true;
    }

    auto ReedSolomonFec::Reconstruct(std::span<const std::span<std::uint8_t>> Shards,
        std::span<bool> Present) const
        -> bool
    {
        const auto Total = TotalCount();
        if (Shards.size() != Total || Present.size() != Total)
        {
            return false;
        }
        const auto ShardSize = Shards[0].size();
        for (const auto& Slice : Shards)
        {
            if (Slice.size() != ShardSize)
            {
                return false;
            }
        }
        bool AllDataPresent = true;
        for (std::size_t I = 0; I < DataShards_; ++I)
        {
            if (!Present[I])
            {
                AllDataPresent = false;
                break;
            }
        }
        if (AllDataPresent)
        {
            return true;
        }
        std::array<std::size_t, MaxDataShards> Available{};
        std::size_t AvailableCount = 0;
        for (std::size_t I = 0; I < Total && AvailableCount < DataShards_; ++I)
        {
            if (Present[I])
            {
                Available[AvailableCount++] = I;
            }
        }
        if (AvailableCount < DataShards_)
        {
            return false;
        }
        // 全栈矩阵求逆，擦除恢复热路径零堆分配。
        std::array<std::uint8_t, MaxDataShards * MaxDataShards> SubMatrix{};
        for (std::size_t Row = 0; Row < DataShards_; ++Row)
        {
            const auto Index = Available[Row];
            if (Index < DataShards_)
            {
                SubMatrix[Row * DataShards_ + Index] = 1;
            }
            else
            {
                const auto ParityRow = Index - DataShards_;
                std::memcpy(SubMatrix.data() + Row * DataShards_,
                    Matrix_.data() + ParityRow * DataShards_, DataShards_);
            }
        }
        if (!InvertMatrix(std::span(SubMatrix).first(DataShards_ * DataShards_), DataShards_))
        {
            return false;
        }
        for (std::size_t Missing = 0; Missing < DataShards_; ++Missing)
        {
            if (Present[Missing])
            {
                continue;
            }
            std::memset(Shards[Missing].data(), 0, ShardSize);
            const auto* InvRow = SubMatrix.data() + Missing * DataShards_;
            for (std::size_t Col = 0; Col < DataShards_; ++Col)
            {
                MulAddSlice(Shards[Missing], Shards[Available[Col]], InvRow[Col]);
            }
            Present[Missing] = true;
        }
        return true;
    }
} // namespace lr
