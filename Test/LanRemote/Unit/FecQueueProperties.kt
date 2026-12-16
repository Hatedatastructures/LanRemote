package org.lanremote.lanremote.fec

import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

private fun CountDownLatch.Await() = check(await(5, TimeUnit.SECONDS)) { "decoder stalled" }

/** 固定计算中的帧，让接收线程确定性地提交完整前缀、溢出帧和新关键帧。 */
private fun Burst(Size: Int, Replace: Boolean, FailOld: Boolean) {
    val Started = CountDownLatch(1)
    val Release = CountDownLatch(1)
    val Done = CountDownLatch(if (Replace) 3 else 1 + minOf(Size, 4))
    val Calls = mutableListOf<Int>()
    val Requested = AtomicInteger()
    lateinit var Worker: Thread
    val Queue = FecDecodeQueue<Int>(
        { Thread(it).also { Thread -> Worker = Thread } },
        { Frame ->
            Calls.add(Frame)
            if (Frame == 0) {
                Started.countDown()
                Release.Await()
            }
            Done.countDown()
            Frame != 0 || !FailOld
        },
        { Requested.incrementAndGet() },
    )
    try {
        check(Queue.AwaitingKey && !Queue.Submit(false, -1))
        check(Queue.Submit(true, 0))
        Started.Await()
        for (Index in 1..Size) check(Queue.Submit(false, Index) == (Index <= 4))
        check(Queue.AwaitingKey == (Size > 4))
        if (Replace) {
            check(Queue.Submit(true, 100))
            check(Queue.Submit(false, 101))
        }
        Release.countDown()
        Done.Await()
        check(Calls == if (Replace) listOf(0, 100, 101) else (0..minOf(Size, 4)).toList())
        check(Queue.AwaitingKey == (!Replace && Size > 4))
        check(Requested.get() == if (Size > 4) 1 else 0)
    } finally {
        Release.countDown()
        Queue.Stop()
        Worker.join(5000)
    }
    check(!Worker.isAlive && Queue.AwaitingKey && !Queue.Submit(true, 102))
}

private fun BrokenChain(Failure: Int, Throw: Boolean) {
    val Release = CountDownLatch(1)
    val Requested = CountDownLatch(1)
    val Recovered = CountDownLatch(1)
    val Calls = mutableListOf<Int>()
    val Queue = FecDecodeQueue<Int>(
        { Thread(it) },
        { Frame ->
            Release.Await()
            Calls.add(Frame)
            if (Frame == Failure && Throw) throw IllegalStateException("synthetic decode error")
            if (Frame == 11) Recovered.countDown()
            Frame != Failure
        },
        { Requested.countDown() },
    )
    try {
        for (Index in 0..4) check(Queue.Submit(Index == 0, Index))
        Release.countDown()
        Requested.Await()
        check(Queue.AwaitingKey && !Queue.Submit(false, 5))
        check(Queue.Submit(true, 10) && Queue.Submit(false, 11))
        Recovered.Await()
        check(Calls == (0..Failure).toList() + listOf(10, 11))
        Queue.Recover()
        check(!Queue.Submit(false, 12))
    } finally {
        Release.countDown()
        Queue.Stop()
    }
}

fun QueueProperties() {
    for (Size in 0..32) {
        Burst(Size, Replace = false, FailOld = false)
        Burst(Size, Replace = true, FailOld = false)
        Burst(Size, Replace = true, FailOld = true)
    }
    for (Index in 0..4) {
        BrokenChain(Index, Throw = false)
        BrokenChain(Index, Throw = true)
    }
    println("99 blocked decoder bursts and 10 broken prediction chains passed")
}
