package org.lanremote.lanremote.phonehost

import java.io.DataInputStream
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/** 从本机媒体进程读一包。只有读满正文后才发布类型和长度，截断时由连接持有者处理 EOF。 */
internal class DaemonFrame {
    var Bytes = ByteArray(0)
        private set
    var Type = 0
        private set
    var Length = 0
        private set

    fun Read(Input: DataInputStream): Boolean {
        val Tag = Input.readUnsignedByte()
        val Size = Input.readInt()
        val Limit = 8 * 1024 * 1024
        if (Size !in 0..Limit) return false
        if (Size > Bytes.size) Bytes = ByteArray(maxOf(Size, Bytes.size * 2).coerceAtMost(Limit))
        Input.readFully(Bytes, 0, Size)
        Type = Tag
        Length = Size
        return true
    }

    /** 目标取得源的正文，源只拿回可复用的存储空间。 */
    fun TakeFrom(Source: DaemonFrame) {
        val Spare = Bytes
        Bytes = Source.Bytes
        Type = Source.Type
        Length = Source.Length
        Source.Bytes = Spare
        Source.Length = 0
    }
}

/** 每次连接独占一条备用发送队列。读取和网络写入都在锁外，两个待发槽不包含正在写出的包。 */
internal class FrameRelay(private val VideoType: Int) {
    enum class Result { Queued, Skip, RequestKey, Closed }
    private enum class State { Ready, Configured, Requested }

    private val Lock = ReentrantLock()
    private val Changed = Lock.newCondition()
    private val Pending = arrayOf(DaemonFrame(), DaemonFrame())
    private var Count = 0
    private var Closed = false
    private var Video = State.Ready

    private fun DaemonFrame.Flags(): Int =
        if (Type == VideoType && Length > 0) Bytes[0].toInt() else 0

    // 只有两个槽，删首项时把第二项前移，空槽留作下次交换。
    private fun Remove(Index: Int) {
        val Spare = Pending[Index]
        Pending[Index] = Pending[--Count]
        Pending[Count] = Spare
    }

    /** 预测帧满队时只请求一次关键帧。配置、关键帧、音频及控制消息按序等待空位或关闭。 */
    fun Offer(Frame: DaemonFrame, Current: () -> Boolean = { true }): Result = Lock.withLock {
        if (Closed || !Current()) return Result.Closed
        if (Frame.Type == VideoType) {
            val Flags = Frame.Flags()
            val Config = Flags and 1 != 0
            val Key = Flags and 2 != 0
            if (!Config && !Key) {
                if (Video == State.Requested) return Result.Skip
                if (Video == State.Configured || Count == Pending.size) {
                    Video = State.Requested
                    return Result.RequestKey
                }
            } else {
                // 新配置使所有旧视频失效。关键帧替换积压视频时保留最近的配置和非视频消息。
                if (Config || Count == Pending.size) {
                    for (I in Count - 1 downTo 0) {
                        val Old = Pending[I]
                        if (Old.Type == VideoType && (Config || Old.Flags() and 1 == 0)) Remove(I)
                    }
                }
                Video = if (Key) State.Ready else State.Configured
            }
        }
        while (!Closed && Current() && Count == Pending.size) Changed.await()
        if (Closed || !Current()) return Result.Closed
        Pending[Count++].TakeFrom(Frame)
        Changed.signalAll()
        Result.Queued
    }

    /** 仅当前写线程调用。下一次取包前，网络层独占 Output 的正文。 */
    fun Take(Output: DaemonFrame): Boolean = Lock.withLock {
        while (!Closed && Count == 0) Changed.await()
        if (Closed) return false
        Output.TakeFrom(Pending[0])
        Remove(0)
        Changed.signalAll()
        true
    }

    fun Close() = Lock.withLock {
        Closed = true
        Reset()
    }

    /** 本机媒体进程更换后，放弃此前待发的包，唤醒可能仍在等待的旧读线程。 */
    fun Reset() = Lock.withLock {
        Count = 0
        Video = State.Ready
        Changed.signalAll()
    }
}
