package org.lanremote.lanremote.fec

import android.os.Process
import android.util.Log
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.SocketTimeoutException
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * 跨平台超低延迟 UDP + GF(2^8) Reed-Solomon FEC + NACK + 动态码率反馈客户端：
 * - 严格隔离网络 I/O 线程（DatagramSocket 收发）与计算线程池（RS-FEC 擦除重建 + AES-256-GCM 整帧解密）；
 * - 丢包 <= ParityShards 时零重传 <0.2ms 瞬时恢复；突发丢包超出冗余时触发选择性 NACK 补发；
 * - 若防火墙阻断 UDP，无缝保留 TCP 链路，零感知回退。
 */
internal class UdpFecClient(
    private val host: String,
    private val udpPort: Int,
    keyBytes: ByteArray,
    private val onPlainPacket: (ByteArray, Int) -> Unit,
    private val onAudioAdpcm: (ByteArray, Int, Int) -> Unit,
    private val OnLoss: (Int, Int, Int) -> Unit,
    private val onRttMs: (Double) -> Unit,
) {
    companion object {
        private const val Tag = "LrUdpFec"
        private const val HeaderSize = 28
        private const val KindVideoShard: Byte = 1
        private const val KindAudioAdpcm: Byte = 2
        private const val KindPong: Byte = 3
        private const val KindInputAck: Byte = 5
        private const val KindClientHello: Byte = 0x10
        private const val KindClientInput: Byte = 0x11
        private const val KindClientNack: Byte = 0x12
        private const val KindClientFeedback: Byte = 0x13
        private const val KindClientPing: Byte = 0x14
        private const val KindClientVoice: Byte = 0x15
        private const val KindClientKeyframe: Byte = 0x16
        private const val KindClientReliableInput: Byte = 0x17
        private const val ReliableRetryNs = 15_000_000L
        private const val ReliableMaxRetries = 8

        private fun slotKey(frameId: Int, sliceIdx: Int): Long =
            (frameId.toLong() shl 4) or (sliceIdx.toLong() and 0x0FL)
    }

    private class PendingReliableInput(
        val seq: Int,
        val payload9: ByteArray,
        var lastSendNs: Long,
        var retries: Int = 0,
    )

    private val keySpec = SecretKeySpec(keyBytes, "AES")
    private val sipKey0 = SipHash13.readKeyPart(keyBytes, 0)
    private val sipKey1 = SipHash13.readKeyPart(keyBytes, 8)
    private val running = AtomicBoolean(false)
    private val closed = AtomicBoolean(false)
    val active = AtomicBoolean(false)
    // 严格关键帧门控：任何 P 帧缺号、超时、槽淘汰或 FEC/GCM 解密失败均立即锁门并请求瞬发 IDR，
    // 严禁向无限 GOP 的 MediaCodec 喂入失步 P 帧，彻底杜绝花屏。
    private val awaitingKeyframe = AtomicBoolean(true)
    private val lastKeyReqNs = AtomicLong(0L)
    private var computeAwaitingKey = true
    private val rxBytesWindow = AtomicLong(0)
    private val lostShardsWindow = AtomicInteger(0)
    private val totalShardsWindow = AtomicInteger(0)
    private val reliableSeq = AtomicInteger(0)
    private val reliableLock = Any()
    private val pendingReliableInputs = ArrayList<PendingReliableInput>(16)
    @Volatile private var lastRttUs: Int = 1000
    @Volatile private var socket: DatagramSocket? = null
    @Volatile private var peerAddr: InetAddress? = null
    private var ioThread: Thread? = null
    private var feedbackThread: Thread? = null
    // 单线程有序计算池（RS-FEC 擦除恢复 + AES-256-GCM 整帧解密）：保帧序且复用缓冲，零阻塞 UDP 网络线程
    private val computePool = Executors.newSingleThreadExecutor { task ->
        Thread({ Process.setThreadPriority(Process.THREAD_PRIORITY_DISPLAY); task.run() }, "LrUdpFecCompute")
    }
    private var reusableCipherFrame = ByteArray(131072)
    private var reusablePlainFrame = ByteArray(131072)
    private val frameCipher = Cipher.getInstance("AES/GCM/NoPadding")

    private fun sendControl(kind: Byte, payload: ByteArray) {
        val sock = socket ?: return
        val addr = peerAddr ?: return
        val out = SipHash13.buildControlPacket(sipKey0, sipKey1, kind, payload)
        runCatching { sock.send(DatagramPacket(out, out.size, addr, udpPort)) }
    }

    fun startHandshake(): Boolean {
        if (closed.get() || udpPort <= 0 || running.getAndSet(true)) return false
        return try {
            val addr = InetAddress.getByName(host)
            val sock = DatagramSocket().apply {
                receiveBufferSize = 2 * 1024 * 1024
                sendBufferSize = 512 * 1024
                trafficClass = 0xB8 // DSCP EF
                soTimeout = 60
            }
            peerAddr = addr
            socket = sock
            val helloNonce = ByteArray(8).also { SipHash13.writeBe64(it, 0, System.nanoTime() / 1000L) }
            val deadline = System.nanoTime() + 260_000_000L
            val recvBuf = ByteArray(2048)
            while (System.nanoTime() < deadline && running.get()) {
                sendControl(KindClientHello, helloNonce)
                try {
                    val pkt = DatagramPacket(recvBuf, recvBuf.size)
                    sock.receive(pkt)
                    if (pkt.length >= 12 && recvBuf[0] == 'L'.code.toByte() && recvBuf[1] == 'U'.code.toByte()) {
                        active.set(true)
                        break
                    }
                } catch (_: SocketTimeoutException) {}
            }
            if (!active.get()) {
                stop()
                return false
            }
            sock.soTimeout = 15
            ioThread = Thread({ runRecvLoop(sock) }, "LrUdpFecIo").apply { start() }
            feedbackThread = Thread({ runFeedbackLoop() }, "LrUdpFecFb").apply { start() }
            Log.i(Tag, "UDP+RS-FEC+NACK channel active -> $host:$udpPort")
            true
        } catch (err: Throwable) {
            Log.w(Tag, "UDP+FEC handshake skipped, staying on TCP: ${err.message}")
            stop()
            false
        }
    }

    fun sendInput(packet5: ByteArray): Boolean =
        if (!active.get()) false else { sendControl(KindClientInput, packet5); true }

    /** 可靠 UDP 离散输入通道：附带单调序号与 15ms 选择性重传直到收到主机 ACK，杜绝无线丢包粘键/丢抬起。 */
    fun sendReliableInput(packet5: ByteArray): Boolean {
        if (!active.get() || packet5.size != 5) return false
        val seq = reliableSeq.incrementAndGet()
        val payload = ByteArray(9)
        SipHash13.writeBe32(payload, 0, seq)
        System.arraycopy(packet5, 0, payload, 4, 5)
        val nowNs = System.nanoTime()
        synchronized(reliableLock) {
            while (pendingReliableInputs.size >= 32) {
                pendingReliableInputs.removeAt(0)
            }
            pendingReliableInputs.add(PendingReliableInput(seq, payload, nowNs))
        }
        sendControl(KindClientReliableInput, payload)
        return true
    }

    private fun ackReliableInput(seq: Int) {
        synchronized(reliableLock) {
            val iter = pendingReliableInputs.iterator()
            while (iter.hasNext()) {
                if (iter.next().seq == seq) {
                    iter.remove()
                    break
                }
            }
        }
    }

    private fun retransmitPendingInputs(nowNs: Long) {
        var toResend: MutableList<ByteArray>? = null
        synchronized(reliableLock) {
            if (pendingReliableInputs.isEmpty()) return
            val iter = pendingReliableInputs.iterator()
            while (iter.hasNext()) {
                val item = iter.next()
                if (nowNs - item.lastSendNs >= ReliableRetryNs) {
                    if (item.retries >= ReliableMaxRetries) {
                        iter.remove()
                    } else {
                        item.retries++
                        item.lastSendNs = nowNs
                        val list = toResend ?: ArrayList<ByteArray>(4).also { toResend = it }
                        list.add(item.payload9)
                    }
                }
            }
        }
        toResend?.forEach { sendControl(KindClientReliableInput, it) }
    }

    fun sendVoice(adpcm: ByteArray): Boolean =
        if (!active.get()) false else { sendControl(KindClientVoice, adpcm); true }

    fun requestKeyframe() {
        if (active.get()) sendControl(KindClientKeyframe, ByteArray(0))
    }

    private fun triggerKeyframeRecovery(nowNs: Long = System.nanoTime()) {
        awaitingKeyframe.set(true)
        val prev = lastKeyReqNs.get()
        if (nowNs - prev >= 80_000_000L && lastKeyReqNs.compareAndSet(prev, nowNs)) {
            requestKeyframe()
        }
    }

    // Count original data shards once per finalized slice. Parity, duplicate
    // datagrams and retransmissions must not inflate the denominator.
    private val LossLock = Any()
    private var Expected = 0
    private var Missing = 0
    private var Recovered = 0

    private fun RecordSlice(Slot: FecFrameSlot, Absent: Int, Restored: Boolean) {
        synchronized(LossLock) {
            Expected += Slot.dataShards
            Missing += Absent
            if (Restored) Recovered += Absent
        }
    }

    private fun Expire(Slot: FecFrameSlot) {
        // Preserve the feedback contract (deficit including parity). The UI
        // counts missing original data only, even when parity arrived first.
        lostShardsWindow.addAndGet(Slot.missingDataCount())
        val Absent = (0 until Slot.dataShards).count { Slot.shards[it] == null }
        RecordSlice(Slot, Absent, false)
    }

    private fun Recover(Slot: FecFrameSlot): Boolean {
        var Absent = 0
        val Ok = ReedSolomonGf256.recoverSlot(Slot) { Count ->
            Absent = Count
            lostShardsWindow.addAndGet(Count)
        }
        RecordSlice(Slot, Absent, Ok)
        return Ok
    }

    private fun runFeedbackLoop() {
        val pingPayload = ByteArray(8)
        val fbPayload = ByteArray(10)
        while (running.get() && active.get()) {
            try {
                SipHash13.writeBe64(pingPayload, 0, System.nanoTime() / 1000L)
                sendControl(KindClientPing, pingPayload)
                val rxBytes = rxBytesWindow.getAndSet(0)
                val lost = lostShardsWindow.getAndSet(0)
                val total = totalShardsWindow.getAndSet(0)
                synchronized(LossLock) {
                    OnLoss(Expected, Missing, Recovered)
                    Expected = 0
                    Missing = 0
                    Recovered = 0
                }
                val lossPermille = if (total > 0) ((lost * 1000) / total).coerceIn(0, 1000) else 0
                val rxKbps = ((rxBytes * 8L * 4L) / 1000L).toInt().coerceAtLeast(0)
                SipHash13.writeBe32(fbPayload, 0, lastRttUs)
                fbPayload[4] = ((lossPermille ushr 8) and 0xFF).toByte()
                fbPayload[5] = (lossPermille and 0xFF).toByte()
                SipHash13.writeBe32(fbPayload, 6, rxKbps)
                sendControl(KindClientFeedback, fbPayload)
                Thread.sleep(250)
            } catch (_: InterruptedException) {
                break
            } catch (_: Throwable) {}
        }
    }

    private fun runRecvLoop(sock: DatagramSocket) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        val buf = ByteArray(2048)
        val pkt = DatagramPacket(buf, buf.size)
        val slots = LinkedHashMap<Long, FecFrameSlot>(24)
        var lastDeliveredFrame = -1
        var lastNackCheckNs = 0L
        var lastRetryCheckNs = 0L

        while (running.get() && active.get()) {
            try {
                sock.receive(pkt)
            } catch (_: SocketTimeoutException) {
                val nowNs = System.nanoTime()
                lastNackCheckNs = nowNs
                lastRetryCheckNs = nowNs
                checkPendingNacks(slots, lastDeliveredFrame)
                retransmitPendingInputs(nowNs)
                continue
            } catch (_: Throwable) {
                if (!running.get()) break
                continue
            }
            val len = pkt.length
            if (len < 12 || buf[0] != 'L'.code.toByte() || buf[1] != 'U'.code.toByte()) continue
            rxBytesWindow.addAndGet(len.toLong())
            when (buf[2]) {
                KindPong -> if (len == 20 && SipHash13.verifyTrailingMac(sipKey0, sipKey1, buf, 12)) {
                    val rttUs = (System.nanoTime() / 1000L - SipHash13.readBe64(buf, 4)).coerceIn(50L, 5_000_000L)
                    lastRttUs = rttUs.toInt()
                    onRttMs(rttUs / 1000.0)
                }
                KindInputAck -> if (len == 16 && SipHash13.verifyTrailingMac(sipKey0, sipKey1, buf, 8)) {
                    ackReliableInput(SipHash13.readBe32(buf, 4))
                }
                KindAudioAdpcm -> if (len > 12 && SipHash13.verifyTrailingMac(sipKey0, sipKey1, buf, len - 8)) {
                    onAudioAdpcm(buf, 4, len - 12)
                }
                KindVideoShard -> {
                    val delivered = ingestVideoShard(buf, len, slots, lastDeliveredFrame)
                    if (delivered > lastDeliveredFrame) {
                        lastDeliveredFrame = delivered
                    } else if (delivered == -2) {
                        val nowNs = System.nanoTime()
                        if (nowNs - lastNackCheckNs >= 4_000_000L) {
                            lastNackCheckNs = nowNs
                            checkPendingNacks(slots, lastDeliveredFrame)
                        }
                    }
                }
            }
            val nowNs = System.nanoTime()
            if (nowNs - lastRetryCheckNs >= ReliableRetryNs) {
                lastRetryCheckNs = nowNs
                retransmitPendingInputs(nowNs)
            }
        }
    }

    private fun isFrameComplete(
        slots: LinkedHashMap<Long, FecFrameSlot>, frameId: Int, sliceCount: Int,
    ): Boolean {
        for (idx in 0 until sliceCount) {
            val sibling = slots[slotKey(frameId, idx)]
            if (sibling == null || !sibling.completed) return false
        }
        return true
    }

    private fun purgeNonKeySlots(slots: LinkedHashMap<Long, FecFrameSlot>) {
        val iter = slots.entries.iterator()
        while (iter.hasNext()) {
            val s = iter.next().value
            if (!s.isKey) {
                if (!s.completed) Expire(s)
                iter.remove()
            }
        }
    }

    private fun dispatchCompletedFrame(
        slots: LinkedHashMap<Long, FecFrameSlot>, frameId: Int, sliceCount: Int,
    ): Boolean {
        if (!isFrameComplete(slots, frameId, sliceCount)) return false
        if (sliceCount > 1) {
            val ordered = Array(sliceCount) { idx -> slots[slotKey(frameId, idx)]!! }
            for (idx in 0 until sliceCount) slots.remove(slotKey(frameId, idx))
            runCatching { computePool.execute { deliverMultiSliceOnCompute(ordered) } }
        } else {
            val slot = slots.remove(slotKey(frameId, 0)) ?: return false
            runCatching { computePool.execute { deliverSlotOnCompute(slot) } }
        }
        return true
    }

    /** 按严格 frameId 连续序号顺序冲刷重排缓存中已就绪的后续帧（避免乱序或跳帧喂入解码器）。 */
    private fun flushContiguousReady(
        slots: LinkedHashMap<Long, FecFrameSlot>, startDelivered: Int,
    ): Int {
        var delivered = startDelivered
        while (!awaitingKeyframe.get()) {
            val nextId = delivered + 1
            val head = slots[slotKey(nextId, 0)] ?: break
            if (!isFrameComplete(slots, nextId, head.sliceCount)) break
            if (!dispatchCompletedFrame(slots, nextId, head.sliceCount)) break
            delivered = nextId
        }
        return delivered
    }

    /** 返回新交付帧号；返回 -2 表示分片已入槽待收齐（可触发 NACK 检查）；其余返回 [lastDeliveredFrame]。 */
    private fun ingestVideoShard(
        buf: ByteArray, len: Int, slots: LinkedHashMap<Long, FecFrameSlot>, lastDeliveredFrame: Int,
    ): Int {
        if (len <= HeaderSize) return lastDeliveredFrame
        val shardSize = len - HeaderSize
        if (!SipHash13.verifyVideoShardMac(sipKey0, sipKey1, buf, HeaderSize, shardSize)) return lastDeliveredFrame
        val frameId = SipHash13.readBe32(buf, 4)
        val shardIdx = buf[8].toInt() and 0xFF
        val dataShards = buf[9].toInt() and 0xFF
        val parityShards = buf[10].toInt() and 0xFF
        val sliceInfo = buf[11].toInt() and 0xFF
        val sliceCount = if (sliceInfo == 0) 1 else ((sliceInfo ushr 4) and 0x0F)
        val sliceIdx = if (sliceInfo == 0) 0 else (sliceInfo and 0x0F)
        val sliceBytes = SipHash13.readBe32(buf, 12)
        val isKey = (buf[3].toInt() and 1) != 0
        val minSliceBytes = if (sliceCount == 1) 29 else 1
        if (sliceCount < 1 || sliceCount > 15 || sliceIdx >= sliceCount ||
            dataShards <= 0 || shardIdx >= dataShards + parityShards ||
            sliceBytes < minSliceBytes || frameId <= lastDeliveredFrame
        ) {
            return lastDeliveredFrame
        }
        // 等待关键帧恢复期间直接丢弃无用 P 帧，避免浪费 FEC 槽位并持续节流请求 IDR
        if (awaitingKeyframe.get() && !isKey) {
            triggerKeyframeRecovery()
            return lastDeliveredFrame
        }
        totalShardsWindow.incrementAndGet()
        val key = slotKey(frameId, sliceIdx)
        val nowNs = System.nanoTime()
        val slot = slots[key] ?: run {
            while (slots.size >= 36) {
                val evicted = slots.remove(slots.keys.first())
                if (evicted != null && !evicted.completed) {
                    Expire(evicted)
                    triggerKeyframeRecovery(nowNs)
                }
            }
            if (awaitingKeyframe.get() && !isKey) return lastDeliveredFrame
            FecFrameSlot(
                frameId, dataShards, parityShards, sliceBytes, shardSize,
                isKey, nowNs, sliceIdx, sliceCount,
            ).also { slots[key] = it }
        }
        if (!slot.insertShard(shardIdx, buf, HeaderSize)) return lastDeliveredFrame
        if (slot.present < slot.dataShards) return -2
        slot.completed = true
        if (!isFrameComplete(slots, frameId, sliceCount)) return -2

        if (isKey) {
            // 完整关键帧到达：解除门控、清理更早旧帧、交付关键帧并冲刷后续连续就绪帧
            awaitingKeyframe.set(false)
            val iter = slots.entries.iterator()
            while (iter.hasNext()) {
                val entry = iter.next()
                if (entry.value.frameId < frameId) {
                    if (!entry.value.completed) Expire(entry.value)
                    iter.remove()
                }
            }
            if (!dispatchCompletedFrame(slots, frameId, sliceCount)) return lastDeliveredFrame
            return flushContiguousReady(slots, maxOf(lastDeliveredFrame, frameId))
        }

        if (awaitingKeyframe.get()) {
            purgeNonKeySlots(slots)
            triggerKeyframeRecovery(nowNs)
            return lastDeliveredFrame
        }

        if (lastDeliveredFrame >= 0 && frameId != lastDeliveredFrame + 1) {
            // 仅当前驱帧 (lastDeliveredFrame + 1) 仍在 25ms 重排窗口内活跃拼装时暂存本帧，
            // 一旦确认前驱缺失或超窗，立即锁门请求 IDR，绝不允许跳帧喂入 MediaCodec 造成永久花屏！
            val expectedPrev = lastDeliveredFrame + 1
            val prevInFlight = slots.values.any {
                it.frameId == expectedPrev && (nowNs - it.createdNs) < 25_000_000L
            }
            if (prevInFlight && frameId - lastDeliveredFrame <= 4) {
                return -2
            }
            purgeNonKeySlots(slots)
            triggerKeyframeRecovery(nowNs)
            return lastDeliveredFrame
        }

        if (!dispatchCompletedFrame(slots, frameId, sliceCount)) return lastDeliveredFrame
        return flushContiguousReady(slots, maxOf(lastDeliveredFrame, frameId))
    }

    private fun checkPendingNacks(slots: LinkedHashMap<Long, FecFrameSlot>, lastDeliveredFrame: Int) {
        val nowNs = System.nanoTime()
        val nackThresholdNs = maxOf(6_000_000L, (lastRttUs.toLong() * 3L) / 2L * 1000L)
        var brokenGap = false
        val iter = slots.entries.iterator()
        while (iter.hasNext()) {
            val slot = iter.next().value
            val ageNs = nowNs - slot.createdNs
            val maxAgeNs = when {
                slot.isKey && slot.sliceCount > 1 -> 140_000_000L
                slot.isKey -> 100_000_000L
                else -> 35_000_000L
            }
            if (ageNs >= maxAgeNs) {
                if (!slot.completed) {
                    Expire(slot)
                    brokenGap = true
                } else if (!slot.isKey && lastDeliveredFrame >= 0 && slot.frameId > lastDeliveredFrame + 1) {
                    // 暂存的后续 P 帧等不到前驱，确认断链
                    brokenGap = true
                }
                iter.remove()
                continue
            }
            if (slot.completed) continue
            if (!slot.nackSent && ageNs >= nackThresholdNs && slot.present < slot.dataShards) {
                val mask = slot.buildNackMask()
                if (mask != 0L) {
                    val nack = if (slot.sliceCount > 1) {
                        ByteArray(13).also {
                            SipHash13.writeBe32(it, 0, slot.frameId)
                            SipHash13.writeBe64(it, 4, mask)
                            it[12] = slot.sliceIdx.toByte()
                        }
                    } else {
                        ByteArray(12).also {
                            SipHash13.writeBe32(it, 0, slot.frameId)
                            SipHash13.writeBe64(it, 4, mask)
                        }
                    }
                    sendControl(KindClientNack, nack)
                    slot.nackSent = true
                }
            }
        }
        if (brokenGap) {
            purgeNonKeySlots(slots)
            triggerKeyframeRecovery(nowNs)
        }
    }

    private fun decryptAndDeliverCipherFrame(cipherLen: Int, isKey: Boolean) {
        if (computeAwaitingKey && !isKey) return
        if (cipherLen < 28) {
            computeAwaitingKey = true
            triggerKeyframeRecovery()
            return
        }
        try {
            frameCipher.init(Cipher.DECRYPT_MODE, keySpec, GCMParameterSpec(128, reusableCipherFrame, 0, 12))
            val expectedPlain = cipherLen - 28
            if (reusablePlainFrame.size < expectedPlain + 32) {
                reusablePlainFrame = ByteArray(maxOf(expectedPlain + 32, reusablePlainFrame.size * 2))
            }
            val plainLen = frameCipher.doFinal(reusableCipherFrame, 12, cipherLen - 12, reusablePlainFrame, 0)
            if (isKey) computeAwaitingKey = false
            onPlainPacket(reusablePlainFrame, plainLen)
        } catch (_: Throwable) {
            computeAwaitingKey = true
            triggerKeyframeRecovery()
        }
    }

    private fun deliverSlotOnCompute(slot: FecFrameSlot) {
        if (!running.get()) return
        if (computeAwaitingKey && !slot.isKey) return
        if (!Recover(slot)) {
            computeAwaitingKey = true
            triggerKeyframeRecovery()
            return
        }
        if (reusableCipherFrame.size < slot.frameBytes) {
            reusableCipherFrame = ByteArray(maxOf(slot.frameBytes, reusableCipherFrame.size * 2))
        }
        val written = ReedSolomonGf256.assembleDataShards(slot, reusableCipherFrame, 0)
        decryptAndDeliverCipherFrame(written, slot.isKey)
    }

    private fun deliverMultiSliceOnCompute(ordered: Array<FecFrameSlot>) {
        if (!running.get()) return
        val isKey = ordered[0].isKey
        if (computeAwaitingKey && !isKey) return
        var totalCipherBytes = 0
        for (slice in ordered) totalCipherBytes += slice.frameBytes
        if (totalCipherBytes < 28) {
            computeAwaitingKey = true
            triggerKeyframeRecovery()
            return
        }
        if (reusableCipherFrame.size < totalCipherBytes) {
            reusableCipherFrame = ByteArray(maxOf(totalCipherBytes, reusableCipherFrame.size * 2))
        }
        var offset = 0
        for (slice in ordered) {
            if (!Recover(slice)) {
                computeAwaitingKey = true
                triggerKeyframeRecovery()
                return
            }
            val written = ReedSolomonGf256.assembleDataShards(slice, reusableCipherFrame, offset)
            if (written != slice.frameBytes) {
                computeAwaitingKey = true
                triggerKeyframeRecovery()
                return
            }
            offset += written
        }
        decryptAndDeliverCipherFrame(offset, isKey)
    }

    fun stop() {
        closed.set(true)
        running.set(false)
        active.set(false)
        synchronized(reliableLock) { pendingReliableInputs.clear() }
        runCatching { socket?.close() }
        socket = null
        ioThread?.interrupt()
        feedbackThread?.interrupt()
        computePool.shutdownNow()
    }
}
