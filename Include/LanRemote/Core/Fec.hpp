#pragma once

/** @file
 * @brief 声明基于 GF(2^8) 柯西矩阵的高吞吐 Reed-Solomon 前向纠错编解码器。
 */

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lr
{
    /** @brief 在 GF(2^8) 域上提供零重传延迟的前向纠错编码与擦除恢复。 */
    class ReedSolomonFec
    {
    public:
        /** @brief 单个纠错组支持的最大数据分片数。 */
        static constexpr std::size_t MaxDataShards = 64;
        /** @brief 单个纠错组支持的最大冗余校验分片数。 */
        static constexpr std::size_t MaxParityShards = 32;

        /**
         * @brief 构造指定分片比例的 Reed-Solomon 编解码器。
         * @param DataShards 数据分片数量，范围 [1, MaxDataShards]。
         * @param ParityShards 冗余分片数量，范围 [1, MaxParityShards]。
         * @throws std::invalid_argument 分片数越界时抛出。
         */
        ReedSolomonFec(std::size_t DataShards, std::size_t ParityShards);

        /** @brief 返回数据分片数量。 */
        [[nodiscard]] auto DataCount() const noexcept
            -> std::size_t
        {
            return DataShards_;
        }

        /** @brief 返回冗余校验分片数量。 */
        [[nodiscard]] auto ParityCount() const noexcept
            -> std::size_t
        {
            return ParityShards_;
        }

        /** @brief 返回总分片数量（数据 + 冗余）。 */
        [[nodiscard]] auto TotalCount() const noexcept
            -> std::size_t
        {
            return DataShards_ + ParityShards_;
        }

        /**
         * @brief 为等长的数据分片生成全部冗余校验分片。
         * @param Data 长度为 DataCount() 的数据分片视图，所有分片长度须相同。
         * @param Parity 长度为 ParityCount() 的输出校验分片视图，长度须与数据分片相同。
         * @return 输入尺寸合法并完成编码后返回真。
         */
        [[nodiscard]] auto Encode(std::span<const std::span<const std::uint8_t>> Data,
            std::span<const std::span<std::uint8_t>> Parity) const
            -> bool;

        /**
         * @brief 将完整载荷均分、补零并纠错编码到带固定步幅的包体中。
         * @param Payload 调用期间只读的非空载荷，不可与输出重叠。
         * @param Bodies 从第一个包的正文起始处借用的连续空间，包间的头部和间隙保持原样。
         * @param Stride 相邻两个正文起始地址间的字节数，至少为载荷长度除以数据片数后向上取整。
         * @return 缓冲区和步幅足够时返回真，参数无效时不写入。
         */
        [[nodiscard]] auto EncodeInterleaved(std::span<const std::uint8_t> Payload,
            std::span<std::uint8_t> Bodies, std::size_t Stride) const
            -> bool;

        /**
         * @brief 从任意不少于 DataCount() 个到达分片中恢复所有缺失的数据分片。
         * @param Shards 长度为 TotalCount() 的所有分片缓冲区（缺失分片须已预分配等长空间）。
         * @param Present 长度为 TotalCount() 的到达标记；恢复成功后缺失的数据分片会被写回并置真。
         * @return 所有缓冲和标记尺寸正确且到达分片足够时返回真。失败时保持输入不变。
         */
        [[nodiscard]] auto Reconstruct(std::span<const std::span<std::uint8_t>> Shards,
            std::span<bool> Present) const
            -> bool;

        /** @brief 返回当前 CPU 实际启用的 GF(2^8) SIMD 指令集名称（"AVX2" / "SSSE3" / "Scalar"）。 */
        [[nodiscard]] static auto ActiveSimdBackend() noexcept
            -> const char*;

        /**
         * @brief 获取缓存的 ReedSolomonFec 实例，消除热路径每帧重建柯西矩阵的堆分配。
         * @param DataShards 数据分片数量，范围 [1, MaxDataShards]。
         * @param ParityShards 冗余分片数量，范围 [1, MaxParityShards]。
         * @return 进程生命周期内复用的只读实例引用。
         */
        [[nodiscard]] static auto Cached(std::size_t DataShards, std::size_t ParityShards)
            -> const ReedSolomonFec&;

    private:
        /** @brief 数据分片数。 */
        std::size_t DataShards_ = 0;
        /** @brief 冗余校验分片数。 */
        std::size_t ParityShards_ = 0;
        /** @brief 柯西校验矩阵，尺寸为 ParityShards_ * DataShards_。 */
        std::vector<std::uint8_t> Matrix_;
    };
} // namespace lr
