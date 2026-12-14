#pragma once

/** @file
 * @brief 共享 IMA-ADPCM 编解码器（供 MobileDirectHost 立体声下行与 VoiceChannel 单声道上行共用）。
 */

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lr::detail
{
    inline constexpr std::array<int, 16> ImaIndexTable{
        -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

    inline constexpr std::array<int, 89> ImaStepTable{
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
        73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
        494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
        2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
        11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

    /** @brief 单声道 IMA-ADPCM 预测器与步长索引状态。 */
    struct ImaAdpcmChannel
    {
        int Predictor = 0;
        int Index = 0;

        [[nodiscard]] auto EncodeSample(int Sample) noexcept -> std::uint8_t
        {
            const int Step = ImaStepTable[static_cast<std::size_t>(Index)];
            int Diff = Sample - Predictor;
            std::uint8_t Code = 0;
            if (Diff < 0)
            {
                Code = 8;
                Diff = -Diff;
            }
            int Delta = Step >> 3;
            if (Diff >= Step)
            {
                Code |= 4;
                Diff -= Step;
                Delta += Step;
            }
            if (Diff >= (Step >> 1))
            {
                Code |= 2;
                Diff -= (Step >> 1);
                Delta += (Step >> 1);
            }
            if (Diff >= (Step >> 2))
            {
                Code |= 1;
                Delta += (Step >> 2);
            }
            Predictor = std::clamp(Predictor + ((Code & 8) ? -Delta : Delta), -32768, 32767);
            Index = std::clamp(Index + ImaIndexTable[Code], 0, 88);
            return Code;
        }

        [[nodiscard]] auto DecodeSample(std::uint8_t Code) noexcept -> std::int16_t
        {
            const int Step = ImaStepTable[static_cast<std::size_t>(Index)];
            int Delta = Step >> 3;
            if (Code & 4)
                Delta += Step;
            if (Code & 2)
                Delta += Step >> 1;
            if (Code & 1)
                Delta += Step >> 2;
            Predictor = std::clamp(Predictor + ((Code & 8) ? -Delta : Delta), -32768, 32767);
            Index = std::clamp(Index + ImaIndexTable[Code & 0x0Fu], 0, 88);
            return static_cast<std::int16_t>(Predictor);
        }
    };

    /** @brief 编码单声道 IMA-ADPCM 块（3 字节头 + 半字节压缩样本）。 */
    [[nodiscard]] inline auto EncodeMonoImaBlock(const std::int16_t* Samples, std::size_t Count,
        ImaAdpcmChannel& State) -> std::vector<std::uint8_t>
    {
        if (Count == 0)
            return {};
        const std::size_t Rem = Count - 1;
        std::vector<std::uint8_t> Out(3 + (Rem + 1) / 2, 0);
        State.Predictor = Samples[0];
        Out[0] = static_cast<std::uint8_t>(State.Predictor & 0xFF);
        Out[1] = static_cast<std::uint8_t>((State.Predictor >> 8) & 0xFF);
        Out[2] = static_cast<std::uint8_t>(State.Index);
        for (std::size_t I = 0; I < Rem; ++I)
        {
            const std::uint8_t Nib = State.EncodeSample(Samples[1 + I]);
            if ((I & 1u) == 0)
                Out[3 + I / 2] = static_cast<std::uint8_t>(Nib & 0x0Fu);
            else
                Out[3 + I / 2] |= static_cast<std::uint8_t>((Nib & 0x0Fu) << 4);
        }
        return Out;
    }

    /** @brief 解码单声道 IMA-ADPCM 块到 PCM16 输出缓冲。 */
    [[nodiscard]] inline auto DecodeMonoImaBlock(std::span<const std::uint8_t> In,
        std::vector<std::int16_t>& Out, std::size_t MaxSamples) -> bool
    {
        if (In.size() < 4 || In.size() > 2048)
            return false;
        ImaAdpcmChannel State{};
        State.Predictor = static_cast<std::int16_t>(std::uint16_t{In[0]} | (std::uint16_t{In[1]} << 8));
        State.Index = std::clamp<int>(In[2], 0, 88);
        const std::size_t ByteCount = In.size() - 3;
        Out.clear();
        Out.reserve(1 + ByteCount * 2);
        Out.push_back(static_cast<std::int16_t>(State.Predictor));
        for (std::size_t I = 0; I < ByteCount; ++I)
        {
            const std::uint8_t Packed = In[3 + I];
            Out.push_back(State.DecodeSample(static_cast<std::uint8_t>(Packed & 0x0Fu)));
            Out.push_back(State.DecodeSample(static_cast<std::uint8_t>((Packed >> 4) & 0x0Fu)));
        }
        if (Out.size() > MaxSamples)
            Out.resize(MaxSamples);
        return true;
    }

    /** @brief 编码交错立体声 IMA-ADPCM 块（6 字节左右声道头 + 每帧 1 字节双半字节）。 */
    inline auto EncodeStereoImaBlock(const std::int16_t* Interleaved, std::size_t Frames,
        ImaAdpcmChannel& Left, ImaAdpcmChannel& Right, std::vector<std::uint8_t>& Out) -> void
    {
        if (Frames == 0)
        {
            Out.clear();
            return;
        }
        Out.resize(6 + (Frames > 1 ? Frames - 1 : 0));
        Left.Predictor = Interleaved[0];
        Right.Predictor = Interleaved[1];
        Out[0] = static_cast<std::uint8_t>(Left.Predictor & 0xFF);
        Out[1] = static_cast<std::uint8_t>((Left.Predictor >> 8) & 0xFF);
        Out[2] = static_cast<std::uint8_t>(Left.Index);
        Out[3] = static_cast<std::uint8_t>(Right.Predictor & 0xFF);
        Out[4] = static_cast<std::uint8_t>((Right.Predictor >> 8) & 0xFF);
        Out[5] = static_cast<std::uint8_t>(Right.Index);
        for (std::size_t F = 1; F < Frames; ++F)
        {
            const std::uint8_t CodeL = Left.EncodeSample(Interleaved[F * 2u]);
            const std::uint8_t CodeR = Right.EncodeSample(Interleaved[F * 2u + 1u]);
            Out[5 + F] = static_cast<std::uint8_t>((CodeL & 0x0Fu) | ((CodeR & 0x0Fu) << 4));
        }
    }
} // namespace lr::detail
