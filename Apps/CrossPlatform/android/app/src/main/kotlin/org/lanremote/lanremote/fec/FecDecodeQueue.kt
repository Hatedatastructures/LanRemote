package org.lanremote.lanremote.fec

import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.ThreadFactory
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/** 单接收线程按帧序提交。计算线程独占每条预测链的解码状态，最多再等待四帧。 */
internal class FecDecodeQueue<T>(
    Threads: ThreadFactory,
    private val Decode: (T) -> Boolean,
    private val RequestKey: () -> Unit,
) {
    private class Chain {
        var Valid = true
    }

    private val Current = AtomicReference<Chain?>()
    private val Worker = ThreadPoolExecutor(1, 1, 0, TimeUnit.MILLISECONDS, ArrayBlockingQueue(4), Threads)
    val AwaitingKey: Boolean get() = Current.get() == null

    /** 接收端发现断链。已完整移交的前缀仍可顺序解码。 */
    fun Recover() {
        Current.set(null)
        RequestKey()
    }

    fun Submit(IsKey: Boolean, Frame: T): Boolean {
        if (Worker.isShutdown) return false
        val Group = if (IsKey) {
            // 新关键帧独立可解码。保留正在计算的帧，取消尚未开始的旧帧。
            Worker.queue.clear()
            Chain().also { Current.set(it) }
        } else {
            Current.get() ?: return false
        }
        try {
            Worker.execute {
                if (!Group.Valid) return@execute
                val Decoded = try {
                    Decode(Frame)
                } catch (_: Exception) {
                    false
                }
                if (!Decoded) {
                    Group.Valid = false
                    // 旧帧的迟到失败不能关闭接收端刚建立的新链。
                    if (Current.compareAndSet(Group, null)) RequestKey()
                }
            }
            return true
        } catch (_: RejectedExecutionException) {
            if (Current.compareAndSet(Group, null) && !Worker.isShutdown) RequestKey()
            return false
        }
    }

    fun Stop() {
        Worker.shutdownNow()
        Current.set(null)
    }
}
