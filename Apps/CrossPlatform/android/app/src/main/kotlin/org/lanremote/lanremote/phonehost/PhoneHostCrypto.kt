package org.lanremote.lanremote.phonehost

import android.content.Context
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.EOFException
import java.io.IOException
import java.math.BigInteger
import java.nio.ByteBuffer
import java.security.AlgorithmParameters
import java.security.KeyFactory
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.MessageDigest
import java.security.SecureRandom
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECParameterSpec
import java.security.spec.ECPoint
import java.security.spec.ECPublicKeySpec
import javax.crypto.Cipher
import javax.crypto.KeyAgreement
import javax.crypto.Mac
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * Isolated crypto and wire framing for the Android PhoneHost module.
 * Uses ephemeral ECDH P-256 + HKDF-SHA256 + AES-256-GCM bidirectional frames,
 * plus constant-time HMAC-SHA256 same-account LAN proof bound to both nonces.
 */
object PhoneHostCrypto {
    const val PHONE_CONTROL_PORT = 45865
    const val PROTOCOL_VERSION = 1
    val HELLO_MAGIC = byteArrayOf('L'.code.toByte(), 'R'.code.toByte(), 'P'.code.toByte(), 'H'.code.toByte())

    const val AUTH_MODE_ACCOUNT = 1
    const val AUTH_MODE_LAN_SHARE = 2

    const val STATUS_OK = 0
    const val STATUS_BUSY = 1
    const val STATUS_DENIED = 2
    const val STATUS_DAEMON_MISSING = 3
    const val STATUS_TIMEOUT = 4

    // Encrypted session frame types (PC <-> PhoneHostService <-> PhoneDaemon)
    const val MSG_START_STREAM = 0x01
    const val MSG_STOP_STREAM = 0x02
    const val MSG_SET_POWER = 0x03
    const val MSG_TOUCH = 0x04
    const val MSG_KEY = 0x05
    const val MSG_SCROLL = 0x06
    const val MSG_CLIPBOARD = 0x07
    const val MSG_KEYFRAME = 0x08
    const val MSG_PING = 0x09
    const val MSG_TEXT = 0x0A
    const val MSG_BIND_DIRECT = 0x0B
    const val MSG_UNBIND_DIRECT = 0x0C
    const val MSG_START_VIRTUAL = 0x0D
    const val MSG_LIST_APPS = 0x0E
    const val MSG_LAUNCH_APP = 0x0F

    const val MSG_HELLO_DAEMON = 0x10
    const val MSG_VIDEO_FRAME = 0x11
    const val MSG_PONG = 0x12
    const val MSG_ERROR = 0x13
    const val MSG_DIRECT_ENDPOINT = 0x14
    const val MSG_APP_LIST = 0x15
    const val MSG_RESIZE_VIRTUAL = 0x16
    const val MSG_SET_AUDIO = 0x17
    const val MSG_AUDIO_FRAME = 0x18

    private val random = SecureRandom()

    fun randomBytes(count: Int): ByteArray = ByteArray(count).also { random.nextBytes(it) }

    fun getOrCreateHostFingerprint(context: Context): ByteArray {
        val prefs = context.getSharedPreferences("lanremote_phone_host", Context.MODE_PRIVATE)
        val saved = prefs.getString("host_fp_hex", null)
        if (saved != null && saved.length == 64) {
            val decoded = fromHex(saved)
            if (decoded != null && decoded.size == 32) {
                return decoded
            }
        }
        val fresh = randomBytes(32)
        prefs.edit().putString("host_fp_hex", toHex(fresh)).apply()
        return fresh
    }

    fun shortFingerprintCode(fp: ByteArray): String {
        val hex = toHex(fp).uppercase()
        return if (hex.length >= 8) "${hex.substring(0, 4)}-${hex.substring(4, 8)}" else hex
    }

    fun toHex(bytes: ByteArray): String {
        val alphabet = "0123456789abcdef"
        val out = CharArray(bytes.size * 2)
        for (i in bytes.indices) {
            val v = bytes[i].toInt() and 0xFF
            out[i * 2] = alphabet[v ushr 4]
            out[i * 2 + 1] = alphabet[v and 0x0F]
        }
        return String(out)
    }

    fun fromHex(hex: String): ByteArray? {
        if (hex.length % 2 != 0) return null
        val out = ByteArray(hex.length / 2)
        for (i in out.indices) {
            val hi = Character.digit(hex[i * 2], 16)
            val lo = Character.digit(hex[i * 2 + 1], 16)
            if (hi < 0 || lo < 0) return null
            out[i] = ((hi shl 4) or lo).toByte()
        }
        return out
    }

    fun generateEcdhKeyPair(): KeyPair {
        val kpg = KeyPairGenerator.getInstance("EC")
        kpg.initialize(ECGenParameterSpec("secp256r1"), random)
        return kpg.generateKeyPair()
    }

    fun encodeUncompressedEcPublicKey(pub: ECPublicKey): ByteArray {
        val point = pub.w
        val out = ByteArray(65)
        out[0] = 0x04
        copyUnsignedFixed(point.affineX, out, 1, 32)
        copyUnsignedFixed(point.affineY, out, 33, 32)
        return out
    }

    fun decodeUncompressedEcPublicKey(raw: ByteArray): ECPublicKey {
        require(raw.size == 65 && raw[0] == 0x04.toByte()) { "Invalid P-256 uncompressed public key" }
        val x = BigInteger(1, raw.copyOfRange(1, 33))
        val y = BigInteger(1, raw.copyOfRange(33, 65))
        val params = AlgorithmParameters.getInstance("EC")
        params.init(ECGenParameterSpec("secp256r1"))
        val spec = params.getParameterSpec(ECParameterSpec::class.java)
        val kf = KeyFactory.getInstance("EC")
        return kf.generatePublic(ECPublicKeySpec(ECPoint(x, y), spec)) as ECPublicKey
    }

    fun deriveSharedSecret(myPair: KeyPair, peerPubRaw: ByteArray): ByteArray {
        val peerKey = decodeUncompressedEcPublicKey(peerPubRaw)
        val ka = KeyAgreement.getInstance("ECDH")
        ka.init(myPair.private)
        ka.doPhase(peerKey, true)
        return ka.generateSecret()
    }

    private fun copyUnsignedFixed(value: BigInteger, dst: ByteArray, offset: Int, length: Int) {
        val src = value.toByteArray()
        val start = if (src.size > length && src[0] == 0.toByte()) 1 else 0
        val count = minOf(length, src.size - start)
        System.arraycopy(src, src.size - count, dst, offset + (length - count), count)
    }

    fun hmacSha256(key: ByteArray, vararg parts: ByteArray): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(key, "HmacSHA256"))
        for (p in parts) {
            if (p.isNotEmpty()) mac.update(p)
        }
        return mac.doFinal()
    }

    fun computeAccountAuthProof(
        accountSecret: ByteArray,
        clientFp: ByteArray,
        serverFp: ByteArray,
        serverNonce: ByteArray,
        clientNonce: ByteArray
    ): ByteArray {
        val domain = "LanRemote-PhoneHostAuth-v1".toByteArray(Charsets.UTF_8)
        return hmacSha256(accountSecret, domain, clientFp, serverFp, serverNonce, clientNonce)
    }

    fun verifyAccountAuthProof(
        accountSecret: ByteArray?,
        clientFp: ByteArray,
        serverFp: ByteArray,
        serverNonce: ByteArray,
        clientNonce: ByteArray,
        received: ByteArray
    ): Boolean {
        if (accountSecret == null || accountSecret.size != 32 || received.size != 32) return false
        val expected = computeAccountAuthProof(accountSecret, clientFp, serverFp, serverNonce, clientNonce)
        return MessageDigest.isEqual(expected, received)
    }

    /**
     * Derives directional AES-256-GCM session keys (c2s, s2c) from ECDH shared secret and handshake nonces.
     */
    fun deriveDirectionalKeys(
        sharedSecret: ByteArray,
        serverNonce: ByteArray,
        clientNonce: ByteArray
    ): Pair<ByteArray, ByteArray> {
        val salt = ByteArray(serverNonce.size + clientNonce.size)
        System.arraycopy(serverNonce, 0, salt, 0, serverNonce.size)
        System.arraycopy(clientNonce, 0, salt, serverNonce.size, clientNonce.size)
        val prk = hmacSha256(salt, sharedSecret)
        val keyC2S = hmacSha256(prk, "LRPH-C2S-v1".toByteArray(Charsets.UTF_8), byteArrayOf(1))
        val keyS2C = hmacSha256(prk, "LRPH-S2C-v1".toByteArray(Charsets.UTF_8), byteArrayOf(1))
        return Pair(keyC2S, keyS2C)
    }
}

/**
 * Bidirectional zero-allocation AES-256-GCM encrypted frame channel (4-byte length + ciphertext+16B tag).
 * Plaintext inside each frame is [1B type][payload...].
 * Reuses native BoringSSL/Conscrypt Cipher instances & pre-allocated buffers to eliminate GC pauses at 120-144fps.
 */
class EncryptedFrameChannel(
    private val input: DataInputStream,
    private val rawOut: java.io.OutputStream,
    readKey: ByteArray,
    writeKey: ByteArray
) {
    private val readSpec = SecretKeySpec(readKey, "AES")
    private val writeSpec = SecretKeySpec(writeKey, "AES")
    private val writeCipher = Cipher.getInstance("AES/GCM/NoPadding")
    private val readCipher = Cipher.getInstance("AES/GCM/NoPadding")
    private val writeNonce = ByteArray(12)
    private val readNonce = ByteArray(12)
    private val typePrefix = ByteArray(1)
    private var writeOutBuf = ByteArray(512 * 1024)
    private var readEncBuf = ByteArray(4096)
    private var readPlainBuf = ByteArray(4096)
    private val writeLock = Any()
    private var readSeq = 0L
    private var writeSeq = 0L

    private fun fillNonce(buf: ByteArray, seq: Long) {
        buf[0] = 0; buf[1] = 0; buf[2] = 0; buf[3] = 0
        buf[4] = (seq ushr 56).toByte()
        buf[5] = (seq ushr 48).toByte()
        buf[6] = (seq ushr 40).toByte()
        buf[7] = (seq ushr 32).toByte()
        buf[8] = (seq ushr 24).toByte()
        buf[9] = (seq ushr 16).toByte()
        buf[10] = (seq ushr 8).toByte()
        buf[11] = seq.toByte()
    }

    @Throws(IOException::class)
    fun writeFrame(type: Int, payload: ByteArray) {
        writeFrameSlice(type, payload, payload.size)
    }

    @Throws(IOException::class)
    fun writeFrameSlice(type: Int, payload: ByteArray, length: Int) {
        synchronized(writeLock) {
            val needed = 4 + 1 + length + 32
            if (writeOutBuf.size < needed) {
                writeOutBuf = ByteArray(maxOf(needed, writeOutBuf.size * 2))
            }
            val seq = writeSeq++
            fillNonce(writeNonce, seq)
            writeCipher.init(Cipher.ENCRYPT_MODE, writeSpec, GCMParameterSpec(128, writeNonce))
            typePrefix[0] = type.toByte()
            var pos = 4
            pos += writeCipher.update(typePrefix, 0, 1, writeOutBuf, pos)
            pos += writeCipher.doFinal(payload, 0, length, writeOutBuf, pos)
            val encLen = pos - 4
            writeOutBuf[0] = (encLen ushr 24).toByte()
            writeOutBuf[1] = (encLen ushr 16).toByte()
            writeOutBuf[2] = (encLen ushr 8).toByte()
            writeOutBuf[3] = encLen.toByte()
            // Single direct socket write per frame: zero BufferedOutputStream copy, zero extra syscall
            rawOut.write(writeOutBuf, 0, pos)
        }
    }

    @Throws(IOException::class)
    fun readFrame(): Pair<Int, ByteArray>? {
        val len = try {
            input.readInt()
        } catch (_: EOFException) {
            return null
        }
        if (len < 17 || len > 8 * 1024 * 1024) {
            throw IOException("Invalid encrypted frame size: $len")
        }
        if (readEncBuf.size < len) {
            readEncBuf = ByteArray(maxOf(len, readEncBuf.size * 2))
        }
        input.readFully(readEncBuf, 0, len)
        val seq = readSeq++
        fillNonce(readNonce, seq)
        readCipher.init(Cipher.DECRYPT_MODE, readSpec, GCMParameterSpec(128, readNonce))
        if (readPlainBuf.size < len) {
            readPlainBuf = ByteArray(maxOf(len, readPlainBuf.size * 2))
        }
        val plainLen = try {
            readCipher.doFinal(readEncBuf, 0, len, readPlainBuf, 0)
        } catch (e: Exception) {
            throw IOException("AEAD authentication failed", e)
        }
        val type = readPlainBuf[0].toInt() and 0xFF
        val body = if (plainLen > 1) readPlainBuf.copyOfRange(1, plainLen) else ByteArray(0)
        return Pair(type, body)
    }
}
