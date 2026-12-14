package org.lanremote.lanremote.desktop

import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicLong

/**
 * 远控渲染与链路遥测统计器：
 * - 追踪滚动有效帧率、1% Low FPS、P95/最大帧间隔、硬件解码延迟、EMA 平滑 RTT 与瞬时码率；
 * - 渲染线程内无额外每帧对象分配，按突发首达即刻上报 / 运动 >=33ms / 静默 200ms 衰减节流输出。
 */
internal class DesktopTelemetryTracker {
    private val DecodedCount = AtomicLong(0)
    private val DroppedCount = AtomicLong(0)
    private val ReceivedBytes = AtomicLong(0)
    private val EnqueueNs = ConcurrentHashMap<Long, Long>()

    @Volatile
    private var SmoothedRttMs: Double = 0.0

    // 以下状态仅在解码输出线程访问
    private var PrevRenderNs = 0L
    private var WindowStartNs = System.nanoTime()
    private var LastEmitNs = WindowStartNs
    private var WindowBytesStart = 0L
    private var DecodeSumMs = 0.0
    private var DecodeSamples = 0
    private val Deltas = ArrayList<Double>(256)
    private val RecentFrameNs = LongArray(32)
    private var RecentCount = 0
    private var RecentHead = 0
    private var InActiveBurst = false
    private var BurstArrived = false
    private var BurstJustStarted = false

    fun RecordReceivedBytes(Bytes: Long) {
        ReceivedBytes.addAndGet(Bytes)
    }

    fun RecordDropped(Count: Long = 1L) {
        if (Count == 1L) DroppedCount.incrementAndGet() else DroppedCount.addAndGet(Count)
    }

    fun RecordRttSampleMs(SampleMs: Double) {
        if (SampleMs in 0.0..5000.0) {
            SmoothedRttMs = if (SmoothedRttMs <= 0.0) SampleMs else SmoothedRttMs * 0.5 + SampleMs * 0.5
        }
    }

    fun RecordFrameEnqueued(PtsUs: Long, EnqueueTimeNs: Long) {
        if (EnqueueNs.size > 128) EnqueueNs.clear()
        EnqueueNs[PtsUs] = EnqueueTimeNs
    }

    fun ResetWindowClock() {
        val NowNs = System.nanoTime()
        WindowStartNs = NowNs
        LastEmitNs = NowNs
    }

    fun OnFrameRendered(PtsUs: Long, NowNs: Long) {
        DecodedCount.incrementAndGet()
        RecentFrameNs[RecentHead] = NowNs
        RecentHead = (RecentHead + 1) and 31
        if (RecentCount < 32) RecentCount++

        val StartNs = EnqueueNs.remove(PtsUs)
        if (StartNs != null && NowNs >= StartNs) {
            DecodeSumMs += (NowNs - StartNs) / 1_000_000.0
            DecodeSamples++
        }

        val IsBurstFrame = PrevRenderNs > 0L && (NowNs - PrevRenderNs) <= 150_000_000L
        if (IsBurstFrame) {
            if (!InActiveBurst) {
                InActiveBurst = true
                BurstJustStarted = true
            }
            BurstArrived = true
        } else {
            InActiveBurst = false
        }
        if (PrevRenderNs > 0L) {
            val DeltaMs = (NowNs - PrevRenderNs) / 1_000_000.0
            if (DeltaMs > 0.5 && DeltaMs < 1000.0) {
                Deltas.add(DeltaMs)
            }
        }
        PrevRenderNs = NowNs
    }

    fun MaybeEmitStats(
        FirstFrame: Boolean,
        Width: Int,
        Height: Int,
        CodecKind: String,
        DecoderName: String,
        Generation: Int,
        Emit: (Map<String, Any?>) -> Unit,
    ) {
        val JustStarted = BurstJustStarted
        val Arrived = BurstArrived
        BurstJustStarted = false
        BurstArrived = false
        if (FirstFrame) return

        // 第 2 帧突发首达零节流即刻上报，持续运动 >=33ms，静默期每 200ms 平滑衰减。
        val StatNowNs = System.nanoTime()
        val SinceEmitNs = StatNowNs - LastEmitNs
        if (!JustStarted && !(Arrived && SinceEmitNs >= 33_000_000L) && SinceEmitNs < 200_000_000L) {
            return
        }

        val ElapsedNs = StatNowNs - WindowStartNs
        val ElapsedSec = maxOf(0.05, ElapsedNs / 1_000_000_000.0)
        val PresentFps = Math.round(ComputeActiveFps(StatNowNs)).toInt()

        var Low1Fps = 0
        var MaxGapMs = 0
        var P95Ms = 0
        if (Deltas.isNotEmpty()) {
            val Sorted = Deltas.sorted()
            MaxGapMs = Math.round(Sorted.last()).toInt()
            P95Ms = Math.round(Sorted[((Sorted.size - 1) * 0.95).toInt()]).toInt()
            val WorstCount = maxOf(1, Math.ceil(Sorted.size * 0.01).toInt())
            var WorstSum = 0.0
            for (I in (Sorted.size - WorstCount) until Sorted.size) {
                WorstSum += Sorted[I]
            }
            Low1Fps = Math.round(1000.0 / maxOf(1.0, WorstSum / WorstCount)).toInt()
        }

        val AvgDecMs = if (DecodeSamples > 0) {
            Math.round((DecodeSumMs / DecodeSamples) * 10.0) / 10.0
        } else {
            0.0
        }
        val CurBytes = ReceivedBytes.get()
        val DeltaBytes = maxOf(0L, CurBytes - WindowBytesStart)
        val Mbps = Math.round((DeltaBytes * 8.0 / (ElapsedSec * 1_000_000.0)) * 10.0) / 10.0
        val MbPerMin = DeltaBytes * 60.0 / (ElapsedSec * 1024.0 * 1024.0)
        val RttRounded = Math.round(SmoothedRttMs * 10.0) / 10.0
        val AgeMs = if (PrevRenderNs > 0L) ((StatNowNs - PrevRenderNs) / 1_000_000L).toInt() else 0

        Emit(
            mapOf(
                "type" to "stats",
                "value" to mapOf(
                    "width" to Width,
                    "height" to Height,
                    "fps" to PresentFps,
                    "presentFps" to PresentFps,
                    "low1Fps" to Low1Fps,
                    "maxGapMs" to MaxGapMs,
                    "p95Ms" to P95Ms,
                    "decodeMs" to AvgDecMs,
                    "rttMs" to RttRounded,
                    "mbps" to Mbps,
                    "codec" to CodecKind.uppercase(),
                    "jbMs" to 0.0,
                    "dropped" to DroppedCount.get(),
                    "decoder" to DecoderName,
                    "lost" to 0,
                    "lossPercent" to 0,
                    "mbPerMinute" to MbPerMin,
                    "age" to AgeMs,
                    "frames" to DecodedCount.get(),
                ),
                "generation" to Generation,
            ),
        )
        LastEmitNs = StatNowNs
        if (ElapsedNs >= 1_000_000_000L) {
            Deltas.clear()
            WindowStartNs = StatNowNs
            WindowBytesStart = CurBytes
            DecodeSumMs = 0.0
            DecodeSamples = 0
        }
    }

    private fun ComputeActiveFps(StatNowNs: Long): Double {
        if (RecentCount <= 0) return 0.0
        var ActiveFps = 0.0
        val NewestIdx = (RecentHead + 31) and 31
        val NewestNs = RecentFrameNs[NewestIdx]
        if (StatNowNs - NewestNs <= 350_000_000L) {
            var BurstCount = 1
            var BurstOldestNs = NewestNs
            var PrevNs = NewestNs
            for (K in 1 until RecentCount) {
                val Idx = (RecentHead + 31 - K) and 31
                val T = RecentFrameNs[Idx]
                if (PrevNs - T > 150_000_000L) break
                BurstOldestNs = T
                PrevNs = T
                BurstCount++
            }
            if (BurstCount >= 2 && NewestNs > BurstOldestNs) {
                ActiveFps = minOf(240.0, (BurstCount - 1) * 1_000_000_000.0 / (NewestNs - BurstOldestNs))
            }
        }
        if (ActiveFps <= 0.0) {
            var Frames1s = 0
            for (K in 0 until RecentCount) {
                val Idx = (RecentHead + 31 - K) and 31
                if (StatNowNs - RecentFrameNs[Idx] <= 1_000_000_000L) Frames1s++
            }
            ActiveFps = Frames1s.toDouble()
        }
        return ActiveFps
    }

    fun ClearPendingTimestamps() {
        EnqueueNs.clear()
    }
}
