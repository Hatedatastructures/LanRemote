package org.lanremote.lanremote.fec

/**
 * SipHash-1-3 MAC 计算、签名与校验，与 C++20 `lr::SipHash13` 按位严格对齐。
 */
internal object SipHash13 {
    private const val ShardKeyMix = -7046029254386353131L

    private fun rotl64(x: Long, bits: Int): Long = (x shl bits) or (x ushr (64 - bits))

    fun readKeyPart(keyBytes: ByteArray, offset: Int): Long =
        (keyBytes[offset].toLong() and 0xFFL) or
            ((keyBytes[offset + 1].toLong() and 0xFFL) shl 8) or
            ((keyBytes[offset + 2].toLong() and 0xFFL) shl 16) or
            ((keyBytes[offset + 3].toLong() and 0xFFL) shl 24) or
            ((keyBytes[offset + 4].toLong() and 0xFFL) shl 32) or
            ((keyBytes[offset + 5].toLong() and 0xFFL) shl 40) or
            ((keyBytes[offset + 6].toLong() and 0xFFL) shl 48) or
            ((keyBytes[offset + 7].toLong() and 0xFFL) shl 56)

    fun readBe32(b: ByteArray, off: Int): Int =
        ((b[off].toInt() and 0xFF) shl 24) or ((b[off + 1].toInt() and 0xFF) shl 16) or
            ((b[off + 2].toInt() and 0xFF) shl 8) or (b[off + 3].toInt() and 0xFF)

    fun writeBe32(b: ByteArray, off: Int, v: Int) {
        b[off] = ((v ushr 24) and 0xFF).toByte()
        b[off + 1] = ((v ushr 16) and 0xFF).toByte()
        b[off + 2] = ((v ushr 8) and 0xFF).toByte()
        b[off + 3] = (v and 0xFF).toByte()
    }

    fun readBe64(b: ByteArray, off: Int): Long {
        var v = 0L
        for (i in 0 until 8) v = (v shl 8) or (b[off + i].toLong() and 0xFFL)
        return v
    }

    fun writeBe64(b: ByteArray, off: Int, v: Long) {
        for (i in 0 until 8) b[off + i] = ((v ushr (56 - i * 8)) and 0xFFL).toByte()
    }

    fun compute(key0: Long, key1: Long, data: ByteArray, offset: Int, length: Int): Long {
        var v0 = 0x736f6d6570736575L xor key0
        var v1 = 0x646f72616e646f6dL xor key1
        var v2 = 0x6c7967656e657261L xor key0
        var v3 = 0x7465646279746573L xor key1

        val blocks = length / 8
        var pos = offset
        for (i in 0 until blocks) {
            val m = readKeyPart(data, pos)
            pos += 8
            v3 = v3 xor m
            // 1 compression round (SipHash-1-3)
            v0 += v1; v1 = rotl64(v1, 13); v1 = v1 xor v0; v0 = rotl64(v0, 32)
            v2 += v3; v3 = rotl64(v3, 16); v3 = v3 xor v2
            v0 += v3; v3 = rotl64(v3, 21); v3 = v3 xor v0
            v2 += v1; v1 = rotl64(v1, 17); v1 = v1 xor v2; v2 = rotl64(v2, 32)
            v0 = v0 xor m
        }

        var tail = (length.toLong() and 0xFFL) shl 56
        val rem = length and 7
        if (rem >= 7) tail = tail or ((data[pos + 6].toLong() and 0xFFL) shl 48)
        if (rem >= 6) tail = tail or ((data[pos + 5].toLong() and 0xFFL) shl 40)
        if (rem >= 5) tail = tail or ((data[pos + 4].toLong() and 0xFFL) shl 32)
        if (rem >= 4) tail = tail or ((data[pos + 3].toLong() and 0xFFL) shl 24)
        if (rem >= 3) tail = tail or ((data[pos + 2].toLong() and 0xFFL) shl 16)
        if (rem >= 2) tail = tail or ((data[pos + 1].toLong() and 0xFFL) shl 8)
        if (rem >= 1) tail = tail or (data[pos].toLong() and 0xFFL)

        v3 = v3 xor tail
        v0 += v1; v1 = rotl64(v1, 13); v1 = v1 xor v0; v0 = rotl64(v0, 32)
        v2 += v3; v3 = rotl64(v3, 16); v3 = v3 xor v2
        v0 += v3; v3 = rotl64(v3, 21); v3 = v3 xor v0
        v2 += v1; v1 = rotl64(v1, 17); v1 = v1 xor v2; v2 = rotl64(v2, 32)
        v0 = v0 xor tail

        v2 = v2 xor 0xFFL
        // 3 finalization rounds
        repeat(3) {
            v0 += v1; v1 = rotl64(v1, 13); v1 = v1 xor v0; v0 = rotl64(v0, 32)
            v2 += v3; v3 = rotl64(v3, 16); v3 = v3 xor v2
            v0 += v3; v3 = rotl64(v3, 21); v3 = v3 xor v0
            v2 += v1; v1 = rotl64(v1, 17); v1 = v1 xor v2; v2 = rotl64(v2, 32)
        }
        return v0 xor v1 xor v2 xor v3
    }

    /** 构造带 `'L','U'` 帧头与尾部 8 字节 SipHash-1-3 MAC 的 UDP 控制包。 */
    fun buildControlPacket(key0: Long, key1: Long, kind: Byte, payload: ByteArray): ByteArray {
        val bodyLen = 4 + payload.size
        val out = ByteArray(bodyLen + 8)
        out[0] = 'L'.code.toByte()
        out[1] = 'U'.code.toByte()
        out[2] = kind
        out[3] = 0
        if (payload.isNotEmpty()) System.arraycopy(payload, 0, out, 4, payload.size)
        writeBe64(out, bodyLen, compute(key0, key1, out, 0, bodyLen))
        return out
    }

    /** 校验末尾 8 字节大端 MAC（覆盖 `[0, bodyLen)`）。 */
    fun verifyTrailingMac(key0: Long, key1: Long, packet: ByteArray, bodyLen: Int): Boolean =
        compute(key0, key1, packet, 0, bodyLen) == readBe64(packet, bodyLen)

    /** 校验视频分片双重 SipHash-1-3 MAC（20 字节帧头与分片载荷分别计算后异或，期望值位于偏移 20）。 */
    fun verifyVideoShardMac(
        key0: Long,
        key1: Long,
        packet: ByteArray,
        headerSize: Int,
        shardSize: Int,
    ): Boolean {
        val expected = compute(key0, key1, packet, 0, 20) xor
            compute(key0 xor ShardKeyMix, key1, packet, headerSize, shardSize)
        return expected == readBe64(packet, 20)
    }
}
