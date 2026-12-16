package org.lanremote.lanremote.phonehost

import java.io.ByteArrayInputStream
import java.io.DataInputStream
import java.io.EOFException
import java.net.InetAddress
import java.net.Socket
import java.nio.ByteBuffer
import java.util.Random
import java.util.concurrent.CountDownLatch
import java.util.concurrent.FutureTask
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

private const val Video = 0x11
private const val Hello = 0x10
private const val Reply = 0x12
private const val Audio = 0x18

private fun Packet(Type: Int, Content: ByteArray): ByteArray =
    ByteBuffer.allocate(5 + Content.size).put(Type.toByte()).putInt(Content.size).put(Content).array()

private fun DaemonFrame.Load(Type: Int, Content: ByteArray) {
    check(Read(DataInputStream(ByteArrayInputStream(Packet(Type, Content)))))
}

private fun ConnectionProperties() {
    val Ipc = DaemonIpc()
    val Local = InetAddress.getByName("127.0.0.1")
    val Frame = DaemonFrame()
    val Random = Random(0x4c524950L)
    Ipc.Listen(0).use { Server ->
        Server.soTimeout = 3000
        check(Server.inetAddress == Local && Server.reuseAddress)
        var Previous: DaemonIpc.Connection? = null
        repeat(64) { I ->
            Socket(Local, Server.localPort).use { Client ->
                Client.soTimeout = 3000
                val Link = Ipc.Attach(Server.accept().apply { soTimeout = 3000 })
                Previous?.let { check(!Ipc.Detach(it)) }
                check(Ipc.Active === Link && Link.Info == null)
                val Width = Random.nextInt(65536)
                val Height = Random.nextInt(65536)
                val Payload = ByteBuffer.allocate(5).putShort(Width.toShort()).putShort(Height.toShort())
                    .put((I and 1).toByte()).array()
                val Input = DataInputStream(Client.getInputStream())
                val Output = Client.getOutputStream()
                val Bytes = Packet(Hello, Payload)
                val Stop = if (I < Bytes.size) I else Bytes.size
                Output.write(Bytes, 0, Stop)
                if (Stop < Bytes.size) {
                    Client.shutdownOutput()
                    check(runCatching { Link.Read(Frame) }.exceptionOrNull() is EOFException)
                    check(Link.Info == null)
                } else {
                    check(Link.Read(Frame) && Frame.Type == Hello && Link.Hello(Frame))
                    check(Link.Info == DaemonIpc.Display(Width, Height, I % 2 == 1))
                    val Body = ByteArray(I * 127).also(Random::nextBytes)
                    check(Link.Send(Reply, Body))
                    check(Input.readUnsignedByte() == Reply && Input.readInt() == Body.size)
                    check(ByteArray(Body.size).also { Input.readFully(it) }.contentEquals(Body))
                }
                if (I % 3 == 0) {
                    check(Ipc.Detach(Link) && Ipc.Active == null)
                    check(!Ipc.Detach(Link))
                }
                Previous = Link
            }
        }
        Ipc.Close()
        check(Ipc.Active == null)
    }
    for (Size in listOf(-1, Int.MIN_VALUE, 8 * 1024 * 1024 + 1, Int.MAX_VALUE)) {
        val Header = ByteBuffer.allocate(5).put(1).putInt(Size).array()
        val Spare = Frame.Bytes
        check(!Frame.Read(DataInputStream(ByteArrayInputStream(Header))))
        check(Frame.Bytes === Spare)
    }
    for (Size in 0..4) {
        Frame.Load(Hello, ByteArray(Size))
        Ipc.Listen(0).use { Server ->
            Socket(Local, Server.localPort).use {
                val Link = Ipc.Attach(Server.accept())
                check(!Link.Hello(Frame) && Link.Info == null)
                Ipc.Close()
            }
        }
    }
}

private data class Expected(
    val Type: Int,
    val Flags: Int,
    val Content: ByteArray,
    val Original: ByteArray
)

/** 独立 FIFO 模型对照生产队列。发送端持有上一帧期间，生产端仍可读入、替换后续帧。 */
private fun RelayProperties() {
    val Random = Random(0x4c524651L)
    val Source = DaemonFrame()
    val Output = DaemonFrame()
    val Queue = FrameRelay(Video)
    val Pending = ArrayList<Expected>()
    var Held: Expected? = null
    var CanPredict = true
    var Requested = false
    var Delivered = 0
    var Requests = 0
    var Skipped = 0
    fun CheckHeld() {
        Held?.let {
            check(Output.Type == it.Type && Output.Length == it.Content.size && Output.Bytes === it.Original)
            check(it.Content.indices.all { I -> it.Content[I] == Output.Bytes[I] })
        }
    }
    fun Take() {
        CheckHeld()
        check(Pending.isNotEmpty() && Queue.Take(Output))
        Held = Pending.removeAt(0)
        CheckHeld()
        ++Delivered
    }
    repeat(65536) { I ->
        if (I % 701 == 0) {
            Queue.Reset()
            Pending.clear()
            CanPredict = true
            Requested = false
        }
        if (Pending.isNotEmpty() && Random.nextInt(5) < 2) Take()
        val Type = when (Random.nextInt(10)) {
            0 -> Reply
            1 -> Audio
            else -> Video
        }
        val Flags = if (Type == Video) when (Random.nextInt(24)) {
            0 -> 1
            1 -> 3
            in 2..6 -> 2
            else -> 0
        } else 0
        val Bytes = ByteArray(1 + Random.nextInt(193)).also(Random::nextBytes)
        Bytes[0] = (Flags or (Random.nextInt(64) shl 2)).toByte()
        Source.Load(Type, Bytes)
        CheckHeld()
        val ExpectedFrame = Expected(Type, Flags, Bytes, Source.Bytes)
        val ExpectedResult = if (Type == Video && Flags == 0 && (!CanPredict || Pending.size == 2)) {
            if (Requested) {
                ++Skipped
                FrameRelay.Result.Skip
            } else {
                ++Requests
                CanPredict = false
                Requested = true
                FrameRelay.Result.RequestKey
            }
        } else {
            if (Flags != 0) {
                if (Flags and 1 != 0) {
                    Pending.removeAll { it.Type == Video }
                } else if (Pending.size == 2) {
                    Pending.removeAll { it.Type == Video && it.Flags and 1 == 0 }
                }
                CanPredict = Flags and 2 != 0
                Requested = false
            }
            if (Pending.size == 2) Take()
            Pending.add(ExpectedFrame)
            FrameRelay.Result.Queued
        }
        check(Queue.Offer(Source) == ExpectedResult)
        CheckHeld()
    }
    while (Pending.isNotEmpty()) Take()
    Queue.Close()
    check(!Queue.Take(Output) && Queue.Offer(Source) == FrameRelay.Result.Closed)
    check(Delivered > 10000 && Requests > 1000 && Skipped > 1000)
    println("relay steps=65536 delivered=$Delivered requested=$Requests skipped=$Skipped")
}

private fun <T> Worker(Action: () -> T): FutureTask<T> {
    val Task = FutureTask<T> { Action() }
    thread(isDaemon = true) { Task.run() }
    return Task
}

private fun LifetimeProperties() {
    repeat(96) { I ->
        val Queue = FrameRelay(Video)
        val Source = DaemonFrame()
        val Output = DaemonFrame()
        repeat(2) {
            Source.Load(Reply, byteArrayOf(it.toByte()))
            check(Queue.Offer(Source) == FrameRelay.Result.Queued)
        }
        val Current = AtomicBoolean(true)
        val Entered = CountDownLatch(1)
        Source.Load(Audio, byteArrayOf(2))
        val Waiter = Worker {
            Queue.Offer(Source) {
                Entered.countDown()
                Current.get()
            }
        }
        check(Entered.await(2, TimeUnit.SECONDS))
        when (I % 3) {
            0 -> Queue.Close()
            1 -> {
                Current.set(false)
                Queue.Reset()
            }
            else -> {
                check(Queue.Take(Output))
                check(Output.Bytes[0].toInt() == 0)
            }
        }
        val Result = Waiter.get(2, TimeUnit.SECONDS)
        if (I % 3 == 2) {
            check(Result == FrameRelay.Result.Queued)
            for (Expected in 1..2) {
                check(Queue.Take(Output))
                check(Output.Bytes[0].toInt() == Expected)
            }
        } else check(Result == FrameRelay.Result.Closed)
        if (I % 3 == 1) {
            check(Queue.Offer(Source) == FrameRelay.Result.Queued)
            check(Queue.Take(Output) && Output.Type == Audio && Output.Bytes[0].toInt() == 2)
        }
        val Empty = Worker { Queue.Take(Output) }
        Queue.Close()
        check(!Empty.get(2, TimeUnit.SECONDS))
    }

    // 大小固定时，最多需要读线程、两个待发槽、写线程各一份正文存储。
    val Queue = FrameRelay(Video)
    val Source = DaemonFrame()
    val Data = ByteArray(1024) { it.toByte() }
    val Storage = mutableSetOf<ByteArray>()
    val Reader = Worker {
        val Output = DaemonFrame()
        repeat(16384) { I ->
            check(Queue.Take(Output))
            check(Output.Length == Data.size)
            check(ByteBuffer.wrap(Output.Bytes).getInt(0) == I)
            check(Output.Bytes[1023] == (-1).toByte())
        }
    }
    try {
        repeat(16384) { I ->
            ByteBuffer.wrap(Data).putInt(I)
            Source.Load(Reply, Data)
            Storage.add(Source.Bytes)
            check(Queue.Offer(Source) == FrameRelay.Result.Queued)
        }
        Reader.get(5, TimeUnit.SECONDS)
        check(Storage.size <= 4)
        println("concurrent FIFO packets=16384 storage=${Storage.size}")
    } finally {
        Queue.Close()
    }
}

fun main() {
    Worker {
        ConnectionProperties()
        RelayProperties()
        LifetimeProperties()
    }.get(45, TimeUnit.SECONDS)
    println("loopback IPC, early EOF, replacement, cancellation and ordered relay passed")
}
