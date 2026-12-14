package org.lanremote.lanremote.fec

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
) {
    val shards = arrayOfNulls<ByteArray>(dataShards + parityShards)
    var present = 0
    var nackSent = false
    var completed = false

    fun missingDataCount(): Int = (dataShards - present).coerceAtLeast(0)

    fun insertShard(shardIdx: Int, packet: ByteArray, headerSize: Int): Boolean {
        if (completed || shards[shardIdx] != null) return false
        val copy = ByteArray(shardSize)
        System.arraycopy(packet, headerSize, copy, 0, shardSize)
        shards[shardIdx] = copy
        present++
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

    private fun invertMatrix(matrix: IntArray, n: Int): Boolean {
        val id = IntArray(n * n)
        for (i in 0 until n) id[i * n + i] = 1
        for (col in 0 until n) {
            var pivot = col
            while (pivot < n && matrix[pivot * n + col] == 0) pivot++
            if (pivot == n) return false
            if (pivot != col) {
                for (k in 0 until n) {
                    val tmpM = matrix[col * n + k]
                    matrix[col * n + k] = matrix[pivot * n + k]
                    matrix[pivot * n + k] = tmpM
                    val tmpI = id[col * n + k]
                    id[col * n + k] = id[pivot * n + k]
                    id[pivot * n + k] = tmpI
                }
            }
            val scale = inv[matrix[col * n + col]]
            if (scale != 1) {
                val sRow = mul[scale]
                for (k in 0 until n) {
                    matrix[col * n + k] = sRow[matrix[col * n + k]].toInt() and 0xFF
                    id[col * n + k] = sRow[id[col * n + k]].toInt() and 0xFF
                }
            }
            for (row in 0 until n) {
                if (row == col) continue
                val factor = matrix[row * n + col]
                if (factor == 0) continue
                val fRow = mul[factor]
                for (k in 0 until n) {
                    matrix[row * n + k] = matrix[row * n + k] xor (fRow[matrix[col * n + k]].toInt() and 0xFF)
                    id[row * n + k] = id[row * n + k] xor (fRow[id[col * n + k]].toInt() and 0xFF)
                }
            }
        }
        System.arraycopy(id, 0, matrix, 0, n * n)
        return true
    }

    fun reconstruct(
        dataShards: Int,
        parityShards: Int,
        shards: Array<ByteArray?>,
        shardLen: Int,
    ): Boolean {
        val total = dataShards + parityShards
        val chosen = IntArray(dataShards)
        var picked = 0
        var missingData = false
        for (i in 0 until total) {
            if (shards[i] != null) {
                if (picked < dataShards) chosen[picked++] = i
            } else if (i < dataShards) {
                missingData = true
            }
        }
        if (!missingData) return true
        if (picked < dataShards) return false

        val sub = IntArray(dataShards * dataShards)
        for (r in 0 until dataShards) {
            val idx = chosen[r]
            if (idx < dataShards) {
                sub[r * dataShards + idx] = 1
            } else {
                val x = idx
                for (c in 0 until dataShards) {
                    sub[r * dataShards + c] = inv[x xor c]
                }
            }
        }
        if (!invertMatrix(sub, dataShards)) return false

        for (d in 0 until dataShards) {
            if (shards[d] != null) continue
            val out = ByteArray(shardLen)
            for (c in 0 until dataShards) {
                val coeff = sub[d * dataShards + c]
                if (coeff == 0) continue
                val src = shards[chosen[c]] ?: return false
                if (coeff == 1) {
                    for (k in 0 until shardLen) {
                        out[k] = (out[k].toInt() xor src[k].toInt()).toByte()
                    }
                } else {
                    val mRow = mul[coeff]
                    for (k in 0 until shardLen) {
                        out[k] = (out[k].toInt() xor (mRow[src[k].toInt() and 0xFF].toInt() and 0xFF)).toByte()
                    }
                }
            }
            shards[d] = out
        }
        return true
    }

    /** 恢复缺失数据分片，返回是否可继续拼帧；通过 [onMissingDataShards] 上报原始丢失分片数。 */
    fun recoverSlot(slot: FecFrameSlot, onMissingDataShards: (Int) -> Unit): Boolean {
        var missing = 0
        for (i in 0 until slot.dataShards) {
            if (slot.shards[i] == null) missing++
        }
        if (missing == 0) return true
        onMissingDataShards(missing)
        return slot.parityShards > 0 && reconstruct(slot.dataShards, slot.parityShards, slot.shards, slot.shardSize)
    }

    /** 将 [slot] 的所有数据分片连续拼装进 [dst]（从 [dstOffset] 起），返回写入字节数；缺失分片返回 -1。 */
    fun assembleDataShards(slot: FecFrameSlot, dst: ByteArray, dstOffset: Int = 0): Int {
        var written = 0
        for (i in 0 until slot.dataShards) {
            val shard = slot.shards[i] ?: return -1
            val take = minOf(shard.size, slot.frameBytes - written)
            if (take <= 0) break
            System.arraycopy(shard, 0, dst, dstOffset + written, take)
            written += take
        }
        return written
    }
}
