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
    private val onRttMs: (Double) -> Unit,
) {
    companion object {
        private const val Tag = "LrUdpFec"
        private const val HeaderSize = 28
        private const val KindVideoShard: Byte = 1
        private const val KindAudioAdpcm: Byte = 2
        private const val KindPong: Byte = 3
        private const val KindClientHello: Byte = 0x10
        private const val KindClientInput: Byte = 0x11
        private const val KindClientNack: Byte = 0x12
        private const val KindClientFeedback: Byte = 0x13
        private const val KindClientPing: Byte = 0x14
        private const val KindClientVoice: Byte = 0x15
        private const val KindClientKeyframe: Byte = 0x16
    }

    private val keySpec = SecretKeySpec(keyBytes, "AES")
    private val sipKey0 = SipHash13.readKeyPart(keyBytes, 0)
    private val sipKey1 = SipHash13.readKeyPart(keyBytes, 8)
    private val running = AtomicBoolean(false)
    private val closed = AtomicBoolean(false)
    val active = AtomicBoolean(false)
    private val rxBytesWindow = AtomicLong(0)
    private val lostShardsWindow = AtomicInteger(0)
    private val totalShardsWindow = AtomicInteger(0)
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
            sock.soTimeout = 100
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

    fun sendVoice(adpcm: ByteArray): Boolean =
        if (!active.get()) false else { sendControl(KindClientVoice, adpcm); true }

    fun requestKeyframe() {
        if (active.get()) sendControl(KindClientKeyframe, ByteArray(0))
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
        val slots = LinkedHashMap<Int, FecFrameSlot>(8)
        var lastDeliveredFrame = -1
        var lastNackCheckNs = 0L

        while (running.get() && active.get()) {
            try {
                sock.receive(pkt)
            } catch (_: SocketTimeoutException) {
                lastNackCheckNs = System.nanoTime()
                checkPendingNacks(slots)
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
                            checkPendingNacks(slots)
                        }
                    }
                }
            }
        }
    }

    /** 返回新交付帧号；返回 -2 表示分片已入槽待收齐（可触发 NACK 检查）；其余返回 [lastDeliveredFrame]。 */
    private fun ingestVideoShard(
        buf: ByteArray, len: Int, slots: LinkedHashMap<Int, FecFrameSlot>, lastDeliveredFrame: Int,
    ): Int {
        if (len <= HeaderSize) return lastDeliveredFrame
        val shardSize = len - HeaderSize
        if (!SipHash13.verifyVideoShardMac(sipKey0, sipKey1, buf, HeaderSize, shardSize)) return lastDeliveredFrame
        val frameId = SipHash13.readBe32(buf, 4)
        val shardIdx = buf[8].toInt() and 0xFF
        val dataShards = buf[9].toInt() and 0xFF
        val parityShards = buf[10].toInt() and 0xFF
        val frameBytes = SipHash13.readBe32(buf, 12)
        if (dataShards <= 0 || shardIdx >= dataShards + parityShards || frameBytes <= 28 || frameId <= lastDeliveredFrame) {
            return lastDeliveredFrame
        }
        totalShardsWindow.incrementAndGet()
        val slot = slots[frameId] ?: run {
            while (slots.size >= 8) {
                slots.remove(slots.keys.first())?.takeIf { !it.completed }?.let { lostShardsWindow.addAndGet(it.missingDataCount()) }
            }
            FecFrameSlot(frameId, dataShards, parityShards, frameBytes, shardSize, (buf[3].toInt() and 1) != 0, System.nanoTime())
                .also { slots[frameId] = it }
        }
        if (!slot.insertShard(shardIdx, buf, HeaderSize)) return lastDeliveredFrame
        if (slot.present < slot.dataShards) return -2
        // 若存在尚未收齐的更早关键帧，禁止后续 P 帧提前推进 lastDeliveredFrame 扼杀该关键帧
        if (!slot.isKey && slots.values.any { it.isKey && !it.completed && it.frameId < frameId }) return lastDeliveredFrame
        slot.completed = true
        val newDelivered = maxOf(lastDeliveredFrame, frameId)
        val iter = slots.entries.iterator()
        while (iter.hasNext()) {
            val entry = iter.next()
            if (entry.key <= newDelivered) {
                if (entry.value !== slot && !entry.value.completed) lostShardsWindow.addAndGet(entry.value.missingDataCount())
                iter.remove()
            }
        }
        // 将 RS-FEC 擦除重建与 AES-256-GCM 整帧解密卸载至有序 ComputePool，网络收包线程零阻塞！
        runCatching { computePool.execute { deliverSlotOnCompute(slot) } }
        return newDelivered
    }

    private fun checkPendingNacks(slots: LinkedHashMap<Int, FecFrameSlot>) {
        val nowNs = System.nanoTime()
        val nackThresholdNs = maxOf(8_000_000L, (lastRttUs.toLong() * 3L) / 2L * 1000L)
        val iter = slots.entries.iterator()
        while (iter.hasNext()) {
            val slot = iter.next().value
            if (slot.completed) continue
            val ageNs = nowNs - slot.createdNs
            if (ageNs >= 90_000_000L) {
                lostShardsWindow.addAndGet(slot.missingDataCount())
                iter.remove()
                continue
            }
            if (!slot.nackSent && ageNs >= nackThresholdNs && slot.present < slot.dataShards) {
                val mask = slot.buildNackMask()
                if (mask != 0L) {
                    val nack = ByteArray(12).also {
                        SipHash13.writeBe32(it, 0, slot.frameId)
                        SipHash13.writeBe64(it, 4, mask)
                    }
                    sendControl(KindClientNack, nack)
                    slot.nackSent = true
                }
            }
        }
    }

    private fun deliverSlotOnCompute(slot: FecFrameSlot) {
        if (!running.get()) return
        if (!ReedSolomonGf256.recoverSlot(slot) { missing -> lostShardsWindow.addAndGet(missing) }) return
        if (reusableCipherFrame.size < slot.frameBytes) {
            reusableCipherFrame = ByteArray(maxOf(slot.frameBytes, reusableCipherFrame.size * 2))
        }
        val written = ReedSolomonGf256.assembleDataShards(slot, reusableCipherFrame)
        if (written < 28) return
        try {
            frameCipher.init(Cipher.DECRYPT_MODE, keySpec, GCMParameterSpec(128, reusableCipherFrame, 0, 12))
            val expectedPlain = written - 28
            if (reusablePlainFrame.size < expectedPlain + 32) {
                reusablePlainFrame = ByteArray(maxOf(expectedPlain + 32, reusablePlainFrame.size * 2))
            }
            val plainLen = frameCipher.doFinal(reusableCipherFrame, 12, written - 12, reusablePlainFrame, 0)
            onPlainPacket(reusablePlainFrame, plainLen)
        } catch (_: Throwable) {}
    }

    fun stop() {
        closed.set(true)
        running.set(false)
        active.set(false)
        runCatching { socket?.close() }
        socket = null
        ioThread?.interrupt()
        feedbackThread?.interrupt()
        computePool.shutdownNow()
    }
}
