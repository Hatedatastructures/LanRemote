package org.lanremote.lanremote.fec

import java.util.concurrent.atomic.AtomicReference

/** 计算线程拼装后交还一组分片。取走后由一个新槽独占，只读写本次分片的有效前缀。 */
internal class FecBuffers {
    private val Spare = AtomicReference<Array<ByteArray?>?>()

    fun Take(): Array<ByteArray?>? = Spare.getAndSet(null)
    fun Return(Slot: FecFrameSlot) = Spare.lazySet(Slot.shards)
}

/** 仅由接收线程持有。相距小于半圈时，在 32 位环上求差，首帧不受初值限制。 */
internal class FecSequence {
    var Last: Int? = null
    fun Distance(Id: Int): Int = Last?.let { Id - it } ?: 1
}

/**
 * 单个 UDP 视频帧的 RS-FEC 分片接收槽位。
 */
internal class FecFrameSlot(
    val frameId: Int,
    val dataShards: Int,
    val parityShards: Int,
    val frameBytes: Int,
    val shardSize: Int,
    val isKey: Boolean,
    val createdNs: Long,
    val sliceIdx: Int = 0,
    val sliceCount: Int = 1,
    Buffers: FecBuffers? = null,
) {
    private val Spare = Buffers?.Take()
    val shards = arrayOfNulls<ByteArray>(dataShards + parityShards)
    var Absent = dataShards
        private set
    var present = 0
        private set
    var nackSent = false
    var completed = false

    fun missingDataCount(): Int = (dataShards - present).coerceAtLeast(0)

    fun insertShard(shardIdx: Int, packet: ByteArray, headerSize: Int): Boolean {
        if (completed || shardIdx !in shards.indices || shards[shardIdx] != null ||
            headerSize !in 0..(packet.size - shardSize)) return false
        val copy = Spare?.getOrNull(shardIdx)?.takeIf { it.size >= shardSize } ?: ByteArray(shardSize)
        System.arraycopy(packet, headerSize, copy, 0, shardSize)
        shards[shardIdx] = copy
        present++
        if (shardIdx < dataShards) Absent--
        return true
    }

    fun Recover(): Boolean {
        if (present < dataShards || !ReedSolomonGf256.reconstruct(dataShards, parityShards, shards, shardSize, Spare))
            return false
        Absent = 0
        return true
    }

    fun buildNackMask(): Long {
        var mask = 0L
        for (i in 0 until minOf(dataShards, 64)) {
            if (shards[i] == null) mask = mask or (1L shl i)
        }
        return mask
    }
}

/**
 * GF(2^8) Reed-Solomon 前向纠错引擎（0x11D 原多项式 + 柯西矩阵），与 C++20 `lr::ReedSolomonFec` 按位对齐。
 */
internal object ReedSolomonGf256 {
    private val exp = IntArray(512)
    private val log = IntArray(256)
    private val inv = IntArray(256)
    private val mul = Array(256) { ByteArray(256) }

    init {
        var v = 1
        for (i in 0 until 255) {
            exp[i] = v
            exp[i + 255] = v
            log[v] = i
            v = v shl 1
            if ((v and 0x100) != 0) v = v xor 0x11D
        }
        inv[0] = 0
        for (i in 1 until 256) {
            inv[i] = exp[255 - log[i]]
        }
        for (a in 0 until 256) {
            val row = mul[a]
            for (b in 0 until 256) {
                row[b] = if (a == 0 || b == 0) 0 else exp[log[a] + log[b]].toByte()
            }
        }
    }

    private fun Product(A: Int, B: Int): Int = mul[A][B].toInt() and 255

    /** 与 C++ 恢复端采用同一柯西插值公式，仅存储选中位置和权重。见 Docs/Invariants.md。 */
    fun reconstruct(
        dataShards: Int,
        parityShards: Int,
        shards: Array<ByteArray?>,
        shardLen: Int,
        Spare: Array<ByteArray?>? = null,
    ): Boolean {
        if (dataShards !in 1..256 || parityShards !in 0..(256 - dataShards) ||
            shards.size < dataShards + parityShards || shardLen < 0) return false
        val Chosen = IntArray(dataShards)
        val Missing = IntArray(minOf(dataShards, parityShards))
        var Count = 0
        var Loss = 0
        for (I in 0 until dataShards + parityShards) {
            val Part = shards[I]
            if (Part != null) {
                if (Part.size < shardLen) return false
                Chosen[Count++] = I
                if (Count == dataShards) break
            } else if (I < dataShards) {
                if (Loss == Missing.size) return false
                Missing[Loss++] = I
            }
        }
        if (Count != dataShards || Loss == 0) return Count == dataShards

        fun Weight(Point: Int): Int {
            var D = 1
            var Q = 1
            for (I in 0 until Loss) {
                D = Product(D, maxOf(1, Point xor Missing[I]))
                Q = Product(Q, maxOf(1, Point xor Chosen[Count - Loss + I]))
            }
            return Product(D, inv[Q])
        }

        val Weights = IntArray(Count) { Weight(Chosen[it]) }
        for (I in 0 until Loss) {
            val Target = Missing[I]
            val Scale = inv[Weight(Target)]
            val Out = Spare?.getOrNull(Target)?.takeIf { it.size >= shardLen }
                ?.apply { fill(0, 0, shardLen) } ?: ByteArray(shardLen)
            for (J in 0 until Count) {
                val Source = Chosen[J]
                val Src = shards[Source]!!
                val Row = mul[Product(Product(Scale, inv[Target xor Source]), Weights[J])]
                for (B in 0 until shardLen) {
                    Out[B] = (Out[B].toInt() xor Row[Src[B].toInt() and 255].toInt()).toByte()
                }
            }
            shards[Target] = Out
        }
        return true
    }

    /** 恢复缺失数据分片，返回是否可继续拼帧；通过 [onMissingDataShards] 上报原始丢失分片数。 */
    fun recoverSlot(slot: FecFrameSlot, onMissingDataShards: (Int) -> Unit): Boolean {
        if (slot.Absent == 0) return true
        onMissingDataShards(slot.Absent)
        return slot.Recover()
    }

    /** 将 [slot] 的所有数据分片连续拼装进 [dst]（从 [dstOffset] 起），返回写入字节数；缺失分片返回 -1。 */
    fun assembleDataShards(slot: FecFrameSlot, dst: ByteArray, dstOffset: Int = 0): Int {
        if (slot.Absent != 0 || slot.frameBytes !in 0..(slot.dataShards * slot.shardSize) ||
            dstOffset !in 0..(dst.size - slot.frameBytes)) return -1
        var written = 0
        for (i in 0 until slot.dataShards) {
            val shard = slot.shards[i] ?: return -1
            val take = minOf(slot.shardSize, slot.frameBytes - written)
            if (take <= 0) break
            System.arraycopy(shard, 0, dst, dstOffset + written, take)
            written += take
        }
        return written
    }
}
