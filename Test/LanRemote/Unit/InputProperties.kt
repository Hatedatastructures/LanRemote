package org.lanremote.lanremote.desktop

import org.lanremote.lanremote.GamepadState
import java.util.Random
import java.util.concurrent.atomic.AtomicBoolean

/** 以真实合并函数和内存发送队列检查多触点、反向位移和输入边沿。 */
private fun Packet(Kind: Int, A: Int, B: Int): ByteArray = byteArrayOf(
    Kind.toByte(), (A shr 8).toByte(), A.toByte(), (B shr 8).toByte(), B.toByte(),
)

private fun TestContacts() {
    for (Kind in listOf(12, 13)) {
        val LastSlot = if (Kind == 12) 9 else 3
        for (Slot in 0..LastSlot) for (Next in 0..LastSlot) {
            for (Phase in 1..4) for (Other in 1..4) for (X in listOf(12, 4095)) {
                val First = Packet(Kind, Phase * 4096 + 5, Slot * 4096 + 1)
                val Last = Packet(Kind, Other * 4096 + X, Next * 4096 + 2024)
                val Tail = First.copyOf()
                val Expected = Slot == Next && Phase == Other && (Phase == 2 || Kind == 13 && Phase == 4)
                val Merged = DesktopWireProtocol.IsCoalescableMove(Last) &&
                    DesktopWireProtocol.TryCoalesceMove(Tail, Last)
                check(Merged == Expected && Tail.contentEquals(if (Expected) Last else First)) {
                    "kind=$Kind slot=$Slot/$Next phase=$Phase/$Other x=$X"
                }
            }
        }
    }
}

private fun TestDeltas() {
    val Rng = Random(0x4c52494eL)
    for (Kind in listOf(7, 10)) repeat(10000) {
        val A = Rng.nextInt(8193) - 4096
        val B = Rng.nextInt(8193) - 4096
        val C = Rng.nextInt(8193) - 4096
        val D = Rng.nextInt(8193) - 4096
        val First = Packet(Kind, A, B)
        val Tail = First.copyOf()
        val Merged = DesktopWireProtocol.TryCoalesceMove(Tail, Packet(Kind, C, D))
        val Expected = (A + C != 0 || B + D != 0) && A + C in -4096..4096 && B + D in -4096..4096 &&
            (Kind == 10 || (A*C >= 0 && B*D >= 0))
        check(Merged == Expected && Tail.contentEquals(if (Expected) Packet(Kind, A+C, B+D) else First)) {
            "kind=$Kind first=($A,$B) second=($C,$D)"
        }
    }
}

private fun TestBurst() {
    val Jobs = ArrayDeque<() -> Unit>()
    val Sent = mutableListOf<ByteArray>()
    val Channel = SessionInputChannel(AtomicBoolean(true), { Jobs.addLast(it) }, { Sent.add(it) })
    for (I in 0..999) {
        val Event = Packet(1, I, I)
        Channel.Enqueue(Event)
        Event.fill(0)
    }
    Channel.Enqueue(Packet(2, 1, 1))
    Channel.Enqueue(Packet(1, 55, 77))
    Channel.Enqueue(Packet(2, 1, 0))
    check(Jobs.size == 1)
    Jobs.removeFirst()()
    val Expected = listOf(Packet(1, 999, 999), Packet(2, 1, 1), Packet(1, 55, 77), Packet(2, 1, 0))
    check(Sent.size == Expected.size && Sent.indices.all { Sent[it].contentEquals(Expected[it]) })
    Sent.clear()
    repeat(80) {
        Channel.Enqueue(Packet(1, it, it))
        Channel.Enqueue(Packet(4, 32, it % 2))
    }
    Jobs.removeFirst()()
    check(Sent.filter { it[0].toInt() == 4 }.map { it[4].toInt() } == List(80) { it % 2 })
}

/** 对照每次扫描完整队列的规范。穿过阈值后仍保留所有离散输入和同样的最早淘汰顺序。 */
private fun TestBacklog() {
    val RandomValue = Random(0x4c524351L)
    repeat(128) { Trial ->
        val Jobs = ArrayDeque<() -> Unit>()
        val Expected = ArrayDeque<ByteArray>()
        val Running = AtomicBoolean(true)
        var Sent = 0
        lateinit var Channel: SessionInputChannel
        fun Push(Event: ByteArray) {
            val Tail = Expected.lastOrNull()
            if (Tail == null || !DesktopWireProtocol.TryCoalesceMove(Tail, Event)) {
                if (Expected.size >= 64) {
                    val Index = Expected.indexOfFirst(DesktopWireProtocol::IsCoalescableMove)
                    if (Index >= 0) Expected.removeAt(Index)
                }
                Expected.addLast(Event.copyOf())
            }
            Channel.Enqueue(Event)
            Event.fill(0)
        }
        Channel = SessionInputChannel(Running, { Jobs.addLast(it) }) { Value ->
            check(Value.contentEquals(Expected.removeFirst())) { "trial=$Trial packet=$Sent" }
            if (++Sent % 9 == 0) Push(Packet(1, Sent, Sent + 1))
        }
        repeat(60 + Trial) { Push(Packet(4, it, it % 2)) }
        repeat(384) { Index ->
            val Event = when (RandomValue.nextInt(8)) {
                0 -> Packet(1, Index, Index)
                1 -> Packet(7, Index, -Index)
                2 -> Packet(12, 8192 + Index, Index)
                3 -> Packet(13, 16384 + Index, Index)
                4 -> Packet(2, 1, Index % 2)
                5 -> Packet(3, if (Index % 2 == 0) 120 else -120, 0)
                else -> Packet(4, Index % 256, Index % 2)
            }
            Push(Event)
        }
        check(Jobs.size == 1)
        Jobs.removeFirst()()
        check(Expected.isEmpty() && Jobs.isEmpty())
        Push(Packet(4, 18, 1))
        Running.set(false)
        Jobs.removeFirst()()
        check(Expected.size == 1 && Jobs.isEmpty())
    }
}

/** 一个槽断开只重置自己。更换监听者后，四个槽都要重新上报当前轴值。 */
private fun TestGamepads() {
    val Rng = Random(0x4c52504144L)
    val Pads = Array(4) { GamepadState() }
    val Last = Array(4) { mutableMapOf<Int, Int>() }
    val Buttons = Array(4) { mutableSetOf<Int>() }
    fun Reset(Slot: Int) {
        Pads[Slot].Reset()
        Last[Slot].clear()
        Buttons[Slot].clear()
    }
    for (Value in listOf(0, 1, 255, 32767, 32768, 65535)) {
        for (Pad in Pads) for (Channel in 1..6) {
            Pad.Reset()
            check(Pad.AxisChanged(Channel, Value) && !Pad.AxisChanged(Channel, Value))
            Pad.Reset()
            check(Pad.AxisChanged(Channel, Value))
        }
    }
    Pads.indices.forEach(::Reset)
    repeat(131072) {
        val Slot = Rng.nextInt(4)
        when (Rng.nextInt(64)) {
            0 -> Pads.indices.forEach(::Reset)
            1 -> Reset(Slot)
            in 2..26 -> {
                val Bit = 1 shl Rng.nextInt(16)
                val Down = Rng.nextBoolean()
                val Changed = if (Down) Buttons[Slot].add(Bit) else Buttons[Slot].remove(Bit)
                val Mask = if (Changed) Buttons[Slot].sum() else null
                check(Pads[Slot].Button(Bit, Down) == Mask)
            }
            else -> {
                val Channel = 1 + Rng.nextInt(6)
                val Value = Rng.nextInt(if (Channel < 5) 65536 else 256)
                check(Pads[Slot].AxisChanged(Channel, Value) == (Last[Slot].put(Channel, Value) != Value))
                check(!Pads[Slot].AxisChanged(Channel, Value))
            }
        }
    }
    println("131072 gamepad button, axis and resubscription steps passed")
}

fun main() {
    TestGamepads()
    for (Flags in 0..3) {
        val Perf = DesktopWireProtocol.EncodeStreamPerf(Flags and 1 != 0, Flags and 2 != 0)
        check(Perf.contentEquals(byteArrayOf(0x0e, Flags.toByte())))
    }
    TestContacts()
    TestDeltas()
    TestBurst()
    TestBacklog()
    println("3712 contact pairs, 20000 relative moves and 128 input backlog traces passed")
}
