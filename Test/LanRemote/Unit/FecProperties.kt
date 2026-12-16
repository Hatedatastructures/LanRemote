package org.lanremote.lanremote.fec

import java.util.Random

/** 4a8f546：独立按多项式长乘产生校验片，验证乱序、缺片、重复片和帧尾裁剪。 */
private fun Multiply(Left: Int, Right: Int): Int {
    var Product = 0
    var Factor = Left
    repeat(8) { Bit ->
        if ((Right shr Bit) and 1 != 0) Product = Product xor Factor
        Factor = Factor shl 1
        if (Factor >= 256) Factor = Factor xor 0x11d
    }
    return Product
}

private fun FrameOrder() {
    val Rng = Random(0x4c52554cL)
    val Order = FecSequence()
    val Boundaries = listOf(0, -1, -2, Int.MIN_VALUE, Int.MAX_VALUE)
    for (Id in Boundaries) check(Order.Distance(Id) == 1)
    repeat(32768) { Trial ->
        val Last = if (Trial < Boundaries.size) Boundaries[Trial] else Rng.nextInt()
        Order.Last = Last
        for (Gap in listOf(-4, -1, 0, 1, 2, 4, Int.MIN_VALUE, Int.MAX_VALUE)) {
            val Id = ((Last.toLong() + Gap) and 0xffffffffL).toInt()
            check(Order.Distance(Id) == Gap) { "last=$Last new=$Id gap=$Gap" }
        }
    }
}

private fun Reuse() {
    val Buffers = FecBuffers()
    fun Insert(Size: Int, Value: Int): FecFrameSlot {
        val Slot = FecFrameSlot(Value, 2, 1, 2 * Size - 1, Size, true, 0, Buffers = Buffers)
        val Packet = ByteArray(Size + 28) { Value.toByte() }
        check(!Slot.insertShard(-1, Packet, 28) && !Slot.insertShard(3, Packet, 28))
        check(!Slot.insertShard(0, Packet, -1) && !Slot.insertShard(0, Packet, 29))
        check(Slot.present == 0 && Slot.Absent == 2)
        check(Slot.insertShard(0, Packet, 28))
        Packet.fill((Value + 1).toByte())
        check(Slot.insertShard(1, Packet, 28))
        check(Slot.Absent == 0 && Slot.present == 2)
        Slot.completed = true
        check(!Slot.insertShard(2, Packet, 28))
        return Slot
    }
    val First = Insert(1320, 1)
    val Prior = First.shards[0]
    Buffers.Return(First)
    val Next = Insert(35, 2)
    check(Next.shards[0] === Prior)
    val Later = Insert(24, 8)
    check(Next.shards[0] !== Later.shards[0])
    val Dst = ByteArray(Next.frameBytes)
    check(ReedSolomonGf256.assembleDataShards(Next, Dst, 1) == -1)
    check(ReedSolomonGf256.assembleDataShards(Next, Dst) == Dst.size)
    check(Dst.indices.all { Dst[it].toInt() == if (it < 35) 2 else 3 })
    Buffers.Return(Later)
    check(Insert(500, 9).shards[0]!!.size >= 500)
}

fun main() {
    QueueProperties()
    FrameOrder()
    Reuse()
    val Rng = Random(0x4c523532L)
    val Buffers = FecBuffers()
    val Table = Array(256) { A -> IntArray(256) { B -> Multiply(A, B) } }
    val Inverse = IntArray(256) { A -> Table[A].indexOf(1) }
    for (K in 1..64) for (M in 1..32) {
        val Size = 1 + Rng.nextInt(65)
        val Length = K * Size - Rng.nextInt(Size)
        val Slot = FecFrameSlot(1, K, M, Length, Size, false, 0, Buffers = Buffers)
        val Data = Array(K) { ByteArray(Size).also(Rng::nextBytes) }
        val Body = ByteArray(K * Size)
        Data.forEachIndexed { I, Block -> Block.copyInto(Body, I * Size) }
        val Order = (0 until K + M).shuffled(Rng)
        var Mask = if (K == 64) -1L else (1L shl K) - 1
        for (I in Order.take(K)) {
            val Packet = ByteArray(Size + 18)
            if (I < K) {
                Data[I].copyInto(Packet, 18)
                Mask = Mask and (1L shl I).inv()
            } else {
                for (C in 0 until K) {
                    val Row = Table[Inverse[I xor C]]
                    for (B in 0 until Size) {
                        val Value = Row[Data[C][B].toInt() and 255]
                        Packet[18 + B] = (Packet[18 + B].toInt() xor Value).toByte()
                    }
                }
            }
            check(Slot.insertShard(I, Packet, 18))
            Packet.fill(0)
            check(!Slot.insertShard(I, Packet, 18))
            check(Slot.buildNackMask() == Mask)
            check(Slot.Absent == java.lang.Long.bitCount(Mask))
            if (Slot.present == K - 1) check(!ReedSolomonGf256.recoverSlot(Slot) {})
        }
        var Missing = 0
        check(ReedSolomonGf256.recoverSlot(Slot) { Missing += it })
        check(Missing == java.lang.Long.bitCount(Mask) && Slot.buildNackMask() == 0L)
        val Result = ByteArray(Length + 2) { 42 }
        check(ReedSolomonGf256.assembleDataShards(Slot, Result, 1) == Length)
        check(Result.first() == 42.toByte() && Result.last() == 42.toByte())
        check(Result.copyOfRange(1, Length + 1).contentEquals(Body.copyOf(Length))) { "K=$K M=$M" }
        Buffers.Return(Slot)
    }
    println("262144 sequence transitions and 2048 Kotlin FEC configurations passed")
}
