package org.lanremote.lanremote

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
 * 跨平台超低延迟 UDP + GF(2^8) Reed-Solomon FEC + NACK + 动态码率反馈引擎：
 * - 与 C++20 `lr::ReedSolomonFec`（0x11D 原多项式 + 柯西矩阵）及 `lr::SipHash13` 按位严格对齐；
 * - 严格隔离网络 I/O 线程（DatagramSocket 收发）与计算线程池（RS-FEC 擦除重建 + AES-256-GCM 整帧解密）；
 * - 丢包 <= ParityShards 时零重传 <0.2ms 瞬时恢复；突发丢包超出冗余时触发选择性 NACK 补发；
 * - 若防火墙阻断 UDP，无缝保留 TCP 链路，零感知回退。
 */
internal object SipHash13 {
    private fun rotl64(x: Long, bits: Int): Long = (x shl bits) or (x ushr (64 - bits))

    fun compute(key0: Long, key1: Long, data: ByteArray, offset: Int, length: Int): Long {
        var v0 = 0x736f6d6570736575L xor key0
        var v1 = 0x646f72616e646f6dL xor key1
        var v2 = 0x6c7967656e657261L xor key0
        var v3 = 0x7465646279746573L xor key1

        val blocks = length / 8
        var pos = offset
        for (i in 0 until blocks) {
            val m = (data[pos].toLong() and 0xFFL) or
                ((data[pos + 1].toLong() and 0xFFL) shl 8) or
                ((data[pos + 2].toLong() and 0xFFL) shl 16) or
                ((data[pos + 3].toLong() and 0xFFL) shl 24) or
                ((data[pos + 4].toLong() and 0xFFL) shl 32) or
                ((data[pos + 5].toLong() and 0xFFL) shl 40) or
                ((data[pos + 6].toLong() and 0xFFL) shl 48) or
                ((data[pos + 7].toLong() and 0xFFL) shl 56)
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
}

internal object ReedSolomonGf256 {
    private val exp = IntArray(512)
    private val log = IntArray(256)
    private val inv = IntArray(256)
    private val mul = Array(256) { ByteArray(256) }

    init {
        var v = 1
        for (i in 0 until 255) {
            exp[i] = v
            exp[i + 255] = v
            log[v] = i
            v = v shl 1
            if ((v and 0x100) != 0) v = v xor 0x11D
        }
        inv[0] = 0
        for (i in 1 until 256) {
            inv[i] = exp[255 - log[i]]
        }
        for (a in 0 until 256) {
            val row = mul[a]
            for (b in 0 until 256) {
                row[b] = if (a == 0 || b == 0) 0 else exp[log[a] + log[b]].toByte()
            }
        }
    }

    private fun invertMatrix(matrix: IntArray, n: Int): Boolean {
        val id = IntArray(n * n)
        for (i in 0 until n) id[i * n + i] = 1
        for (col in 0 until n) {
            var pivot = col
            while (pivot < n && matrix[pivot * n + col] == 0) pivot++
            if (pivot == n) return false
            if (pivot != col) {
                for (k in 0 until n) {
                    val tmpM = matrix[col * n + k]
                    matrix[col * n + k] = matrix[pivot * n + k]
                    matrix[pivot * n + k] = tmpM
                    val tmpI = id[col * n + k]
                    id[col * n + k] = id[pivot * n + k]
                    id[pivot * n + k] = tmpI
                }
            }
            val scale = inv[matrix[col * n + col]]
            if (scale != 1) {
                val sRow = mul[scale]
                for (k in 0 until n) {
                    matrix[col * n + k] = sRow[matrix[col * n + k]].toInt() and 0xFF
                    id[col * n + k] = sRow[id[col * n + k]].toInt() and 0xFF
                }
            }
            for (row in 0 until n) {
                if (row == col) continue
                val factor = matrix[row * n + col]
                if (factor == 0) continue
                val fRow = mul[factor]
                for (k in 0 until n) {
                    matrix[row * n + k] = matrix[row * n + k] xor (fRow[matrix[col * n + k]].toInt() and 0xFF)
                    id[row * n + k] = id[row * n + k] xor (fRow[id[col * n + k]].toInt() and 0xFF)
                }
            }
        }
        System.arraycopy(id, 0, matrix, 0, n * n)
        return true
    }

    fun reconstruct(
        dataShards: Int,
        parityShards: Int,
        shards: Array<ByteArray?>,
        shardLen: Int,
    ): Boolean {
        val total = dataShards + parityShards
        val chosen = IntArray(dataShards)
        var picked = 0
        var missingData = false
        for (i in 0 until total) {
            if (shards[i] != null) {
                if (picked < dataShards) chosen[picked++] = i
            } else if (i < dataShards) {
                missingData = true
            }
        }
        if (!missingData) return true
        if (picked < dataShards) return false

        val sub = IntArray(dataShards * dataShards)
        for (r in 0 until dataShards) {
            val idx = chosen[r]
            if (idx < dataShards) {
                sub[r * dataShards + idx] = 1
            } else {
                val x = idx
                for (c in 0 until dataShards) {
                    sub[r * dataShards + c] = inv[x xor c]
                }
            }
        }
        if (!invertMatrix(sub, dataShards)) return false

        for (d in 0 until dataShards) {
            if (shards[d] != null) continue
            val out = ByteArray(shardLen)
            for (c in 0 until dataShards) {
                val coeff = sub[d * dataShards + c]
                if (coeff == 0) continue
                val src = shards[chosen[c]] ?: return false
                if (coeff == 1) {
                    for (k in 0 until shardLen) {
                        out[k] = (out[k].toInt() xor src[k].toInt()).toByte()
                    }
                } else {
                    val mRow = mul[coeff]
                    for (k in 0 until shardLen) {
                        out[k] = (out[k].toInt() xor (mRow[src[k].toInt() and 0xFF].toInt() and 0xFF)).toByte()
                    }
                }
            }
            shards[d] = out
        }
        return true
    }
}

internal class UdpFecClient(
    private val host: String,
    private val udpPort: Int,
    private val keyBytes: ByteArray,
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

    private class FrameSlot(
        val frameId: Int,
        val dataShards: Int,
        val parityShards: Int,
        val frameBytes: Int,
        val shardSize: Int,
        val isKey: Boolean,
        val createdNs: Long,
    ) {
        val shards = arrayOfNulls<ByteArray>(dataShards + parityShards)
        var present = 0
        var nackSent = false
        var completed = false
    }

    private val keySpec = SecretKeySpec(keyBytes, "AES")
    private val sipKey0 = readLe64(keyBytes, 0)
    private val sipKey1 = readLe64(keyBytes, 8)
    private val running = AtomicBoolean(false)
    private val closed = AtomicBoolean(false)
    val active = AtomicBoolean(false)
    private val fecRecoveredFrames = AtomicLong(0)
    private val nackRequestsSent = AtomicLong(0)
    private val rxBytesWindow = AtomicLong(0)
    private val lostShardsWindow = AtomicInteger(0)
    private val totalShardsWindow = AtomicInteger(0)
    @Volatile
    private var lastRttUs: Int = 1000
    @Volatile
    private var socket: DatagramSocket? = null
    @Volatile
    private var peerAddr: InetAddress? = null
    private var ioThread: Thread? = null
    private var feedbackThread: Thread? = null
    // 单线程有序计算池（RS-FEC 擦除恢复 + AES-256-GCM 整帧解密）：保帧序且复用缓冲区，零阻塞 UDP 网络线程
    private val computePool = Executors.newSingleThreadExecutor { task ->
        Thread({
            Process.setThreadPriority(Process.THREAD_PRIORITY_DISPLAY)
            task.run()
        }, "LrUdpFecCompute")
    }
    private var reusableCipherFrame = ByteArray(131072)
    private var reusablePlainFrame = ByteArray(131072)
    private val tlsCipher = ThreadLocal.withInitial { Cipher.getInstance("AES/GCM/NoPadding") }

    private fun readLe64(b: ByteArray, off: Int): Long =
        (b[off].toLong() and 0xFFL) or
            ((b[off + 1].toLong() and 0xFFL) shl 8) or
            ((b[off + 2].toLong() and 0xFFL) shl 16) or
            ((b[off + 3].toLong() and 0xFFL) shl 24) or
            ((b[off + 4].toLong() and 0xFFL) shl 32) or
            ((b[off + 5].toLong() and 0xFFL) shl 40) or
            ((b[off + 6].toLong() and 0xFFL) shl 48) or
            ((b[off + 7].toLong() and 0xFFL) shl 56)

    private fun readBe32(b: ByteArray, off: Int): Int =
        ((b[off].toInt() and 0xFF) shl 24) or
            ((b[off + 1].toInt() and 0xFF) shl 16) or
            ((b[off + 2].toInt() and 0xFF) shl 8) or
            (b[off + 3].toInt() and 0xFF)

    private fun readBe64(b: ByteArray, off: Int): Long {
        var v = 0L
        for (i in 0 until 8) v = (v shl 8) or (b[off + i].toLong() and 0xFFL)
        return v
    }

    private fun writeBe32(b: ByteArray, off: Int, v: Int) {
        b[off] = ((v ushr 24) and 0xFF).toByte()
        b[off + 1] = ((v ushr 16) and 0xFF).toByte()
        b[off + 2] = ((v ushr 8) and 0xFF).toByte()
        b[off + 3] = (v and 0xFF).toByte()
    }

    private fun writeBe64(b: ByteArray, off: Int, v: Long) {
        for (i in 0 until 8) b[off + i] = ((v ushr (56 - i * 8)) and 0xFFL).toByte()
    }

    private fun sendControl(kind: Byte, payload: ByteArray) {
        val sock = socket ?: return
        val addr = peerAddr ?: return
        val out = ByteArray(4 + payload.size + 8)
        out[0] = 'L'.code.toByte()
        out[1] = 'U'.code.toByte()
        out[2] = kind
        out[3] = 0
        if (payload.isNotEmpty()) System.arraycopy(payload, 0, out, 4, payload.size)
        val mac = SipHash13.compute(sipKey0, sipKey1, out, 0, 4 + payload.size)
        writeBe64(out, 4 + payload.size, mac)
        runCatching { sock.send(DatagramPacket(out, out.size, addr, udpPort)) }
    }

    fun startHandshake(): Boolean {
        if (closed.get() || udpPort <= 0 || running.getAndSet(true)) return false
        return try {
            val addr = InetAddress.getByName(host)
            val sock = DatagramSocket()
            sock.receiveBufferSize = 2 * 1024 * 1024
            sock.sendBufferSize = 512 * 1024
            sock.trafficClass = 0xB8 // DSCP EF
            sock.soTimeout = 60
            peerAddr = addr
            socket = sock

            val helloNonce = ByteArray(8)
            writeBe64(helloNonce, 0, System.nanoTime() / 1000L)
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
                } catch (_: SocketTimeoutException) {
                }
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

    fun sendInput(packet5: ByteArray): Boolean {
        if (!active.get()) return false
        sendControl(KindClientInput, packet5)
        return true
    }

    fun sendVoice(adpcm: ByteArray): Boolean {
        if (!active.get()) return false
        sendControl(KindClientVoice, adpcm)
        return true
    }

    fun requestKeyframe() {
        if (active.get()) sendControl(KindClientKeyframe, ByteArray(0))
    }

    private fun runFeedbackLoop() {
        val pingPayload = ByteArray(8)
        val fbPayload = ByteArray(10)
        while (running.get() && active.get()) {
            try {
                writeBe64(pingPayload, 0, System.nanoTime() / 1000L)
                sendControl(KindClientPing, pingPayload)

                val rxBytes = rxBytesWindow.getAndSet(0)
                val lost = lostShardsWindow.getAndSet(0)
                val total = totalShardsWindow.getAndSet(0)
                val lossPermille = if (total > 0) ((lost * 1000) / total).coerceIn(0, 1000) else 0
                val rxKbps = ((rxBytes * 8L * 4L) / 1000L).toInt().coerceAtLeast(0)
                writeBe32(fbPayload, 0, lastRttUs)
                fbPayload[4] = ((lossPermille ushr 8) and 0xFF).toByte()
                fbPayload[5] = (lossPermille and 0xFF).toByte()
                writeBe32(fbPayload, 6, rxKbps)
                sendControl(KindClientFeedback, fbPayload)
                Thread.sleep(250)
            } catch (_: InterruptedException) {
                break
            } catch (_: Throwable) {
            }
        }
    }

    private fun runRecvLoop(sock: DatagramSocket) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        val buf = ByteArray(2048)
        val pkt = DatagramPacket(buf, buf.size)
        val slots = LinkedHashMap<Int, FrameSlot>(8)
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
            val kind = buf[2]

            if (kind == KindPong && len == 20) {
                val expected = SipHash13.compute(sipKey0, sipKey1, buf, 0, 12)
                if (expected == readBe64(buf, 12)) {
                    val sentUs = readBe64(buf, 4)
                    val nowUs = System.nanoTime() / 1000L
                    val rttUs = (nowUs - sentUs).coerceIn(50L, 5_000_000L)
                    lastRttUs = rttUs.toInt()
                    onRttMs(rttUs / 1000.0)
                }
                continue
            }
            if (kind == KindAudioAdpcm && len > 12) {
                val bodyLen = len - 8
                val expected = SipHash13.compute(sipKey0, sipKey1, buf, 0, bodyLen)
                if (expected == readBe64(buf, bodyLen)) {
                    onAudioAdpcm(buf, 4, bodyLen - 4)
                }
                continue
            }
            if (kind != KindVideoShard || len <= HeaderSize) continue

            val shardSize = len - HeaderSize
            val macExpected = SipHash13.compute(sipKey0, sipKey1, buf, 0, 20) xor
                SipHash13.compute(sipKey0 xor -7046029254386353131L, sipKey1, buf, HeaderSize, shardSize)
            if (macExpected != readBe64(buf, 20)) continue

            val flags = buf[3].toInt() and 0xFF
            val frameId = readBe32(buf, 4)
            val shardIdx = buf[8].toInt() and 0xFF
            val dataShards = buf[9].toInt() and 0xFF
            val parityShards = buf[10].toInt() and 0xFF
            val frameBytes = readBe32(buf, 12)
            val totalShards = dataShards + parityShards
            if (dataShards <= 0 || shardIdx >= totalShards || frameBytes <= 28) continue
            if (frameId <= lastDeliveredFrame) continue

            totalShardsWindow.incrementAndGet()
            var slot = slots[frameId]
            if (slot == null) {
                // 淘汰过期未完整旧帧并统计丢失分片
                while (slots.size >= 8) {
                    val oldestKey = slots.keys.first()
                    val oldest = slots.remove(oldestKey)
                    if (oldest != null && !oldest.completed) {
                        lostShardsWindow.addAndGet((oldest.dataShards - oldest.present).coerceAtLeast(0))
                    }
                }
                slot = FrameSlot(
                    frameId = frameId,
                    dataShards = dataShards,
                    parityShards = parityShards,
                    frameBytes = frameBytes,
                    shardSize = shardSize,
                    isKey = (flags and 1) != 0,
                    createdNs = System.nanoTime(),
                )
                slots[frameId] = slot
            }
            if (slot.completed || slot.shards[shardIdx] != null) continue
            val shardCopy = ByteArray(shardSize)
            System.arraycopy(buf, HeaderSize, shardCopy, 0, shardSize)
            slot.shards[shardIdx] = shardCopy
            slot.present++

            if (slot.present >= slot.dataShards) {
                // 若存在尚未收齐的更早关键帧，禁止后续 P 帧提前推进 lastDeliveredFrame 扼杀该关键帧
                val hasOlderPendingKey = !slot.isKey &&
                    slots.values.any { it.isKey && !it.completed && it.frameId < frameId }
                if (!hasOlderPendingKey) {
                    slot.completed = true
                    if (frameId > lastDeliveredFrame) lastDeliveredFrame = frameId
                    val finishedSlot = slot
                    // 清理所有 <= lastDeliveredFrame 的旧槽位，避免已过期帧继续触发无效 NACK
                    val iter = slots.entries.iterator()
                    while (iter.hasNext()) {
                        val entry = iter.next()
                        if (entry.key <= lastDeliveredFrame) {
                            val old = entry.value
                            if (old !== finishedSlot && !old.completed) {
                                lostShardsWindow.addAndGet((old.dataShards - old.present).coerceAtLeast(0))
                            }
                            iter.remove()
                        }
                    }
                    // 将 RS-FEC 擦除重建与 AES-256-GCM 整帧解密卸载至有序 ComputePool，网络收包线程零阻塞！
                    runCatching { computePool.execute { deliverSlotOnCompute(finishedSlot) } }
                }
            } else {
                val nowNs = System.nanoTime()
                if (nowNs - lastNackCheckNs >= 4_000_000L) {
                    lastNackCheckNs = nowNs
                    checkPendingNacks(slots)
                }
            }
        }
    }

    private fun checkPendingNacks(slots: LinkedHashMap<Int, FrameSlot>) {
        val nowNs = System.nanoTime()
        val nackThresholdNs = maxOf(8_000_000L, (lastRttUs.toLong() * 3L) / 2L * 1000L)
        val iter = slots.entries.iterator()
        while (iter.hasNext()) {
            val slot = iter.next().value
            if (slot.completed) continue
            val ageNs = nowNs - slot.createdNs
            // 超过 90ms 仍未收齐的旧帧（含过期关键帧）强制淘汰，防止阻塞后续帧交付
            if (ageNs >= 90_000_000L) {
                lostShardsWindow.addAndGet((slot.dataShards - slot.present).coerceAtLeast(0))
                iter.remove()
                continue
            }
            if (!slot.nackSent && ageNs >= nackThresholdNs && slot.present < slot.dataShards) {
                var mask = 0L
                for (i in 0 until minOf(slot.dataShards, 64)) {
                    if (slot.shards[i] == null) mask = mask or (1L shl i)
                }
                if (mask != 0L) {
                    val nack = ByteArray(12)
                    writeBe32(nack, 0, slot.frameId)
                    writeBe64(nack, 4, mask)
                    sendControl(KindClientNack, nack)
                    slot.nackSent = true
                    nackRequestsSent.incrementAndGet()
                }
            }
        }
    }

    private fun deliverSlotOnCompute(slot: FrameSlot) {
        if (!running.get()) return
        var missingDataCount = 0
        for (i in 0 until slot.dataShards) {
            if (slot.shards[i] == null) {
                missingDataCount++
            }
        }
        if (missingDataCount > 0) {
            lostShardsWindow.addAndGet(missingDataCount)
            if (slot.parityShards <= 0 ||
                !ReedSolomonGf256.reconstruct(slot.dataShards, slot.parityShards, slot.shards, slot.shardSize)
            ) {
                return
            }
            fecRecoveredFrames.incrementAndGet()
        }

        // 重组加密整帧 [Nonce(12) + Ciphertext + Tag(16)] 并执行单次 AES-256-GCM 解密（复用单线程缓冲零 GC）
        if (reusableCipherFrame.size < slot.frameBytes) {
            reusableCipherFrame = ByteArray(maxOf(slot.frameBytes, reusableCipherFrame.size * 2))
        }
        val cipherFrame = reusableCipherFrame
        var written = 0
        for (i in 0 until slot.dataShards) {
            val s = slot.shards[i] ?: return
            val take = minOf(s.size, slot.frameBytes - written)
            if (take <= 0) break
            System.arraycopy(s, 0, cipherFrame, written, take)
            written += take
        }
        if (written < 28) return
        try {
            val cipher = tlsCipher.get() ?: return
            cipher.init(Cipher.DECRYPT_MODE, keySpec, GCMParameterSpec(128, cipherFrame, 0, 12))
            val expectedPlain = written - 28
            if (reusablePlainFrame.size < expectedPlain + 32) {
                reusablePlainFrame = ByteArray(maxOf(expectedPlain + 32, reusablePlainFrame.size * 2))
            }
            val plainLen = cipher.doFinal(cipherFrame, 12, written - 12, reusablePlainFrame, 0)
            onPlainPacket(reusablePlainFrame, plainLen)
        } catch (_: Throwable) {
        }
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
