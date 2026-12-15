package org.lanremote.phonehost.daemon;

import android.os.Process;
import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.OutputStream;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.security.MessageDigest;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicBoolean;
import javax.crypto.Cipher;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * Direct shell-process encrypted media & input transport (TCP 45867) + active session resource scheduler.
 *
 * Video frames retain decode order. After a queue timeout the encoder must skip dependent frames
 * until the next sync frame. Control replies and audio have separate slots.
 */
final class DirectTransport {
    static final int DIRECT_MEDIA_PORT = 45867;
    private static final int PKT_VIDEO_FRAME = 0x11;
    private static final int PKT_AUDIO_FRAME = 0x18;

    interface CommandListener {
        void onDirectConnected(byte[] initialStartCfg);
        void onDirectCommand(int type, byte[] body);
        void onDirectDisconnected();
    }

    private static final class TxSlot {
        int type = 0;
        boolean isConfig = false;
        long ptsUs;
        long encodedUs;
        boolean isKey = false;
        byte[] payload = new byte[256 * 1024];
        int length = 0;
        boolean ready = false;
    }

    private static volatile boolean slowWrite;
    // Keep a long stall until the encoder has observed it, even if the next write is fast.
    private static final AtomicBoolean writerStalled = new AtomicBoolean();

    static boolean takeWriterStall() {
        return writerStalled.getAndSet(false);
    }

    static boolean hasWritePressure() {
        return slowWrite;
    }

    private static final Object TX_LOCK = new Object();
    private static final Object RING_LOCK = new Object();
    // Two waiting slots in addition to the packet already owned by the writer.
    private static final long FRAME_WAIT_NS = 18_000_000L;
    private static final int RING_CAP = 2;
    private static final int RING_MASK = RING_CAP - 1;
    private static final TxSlot[] VIDEO_SLOTS = new TxSlot[RING_CAP];
    static {
        for (int i = 0; i < RING_CAP; i++) {
            VIDEO_SLOTS[i] = new TxSlot();
        }
    }
    private static int ringReadIdx = 0;
    private static int ringWriteIdx = 0;

    // The writer serializes switching markers with media. A pong cannot overwrite an offer or app list.
    private static final class Reply {
        final int type;
        final byte[] data;
        Reply(int type, byte[] body, int length) {
            this.type = type;
            data = Arrays.copyOf(body, length);
        }
    }

    private static final ArrayDeque<Reply> replies = new ArrayDeque<>();
    private static volatile MediaDatagrams udp;

    // 4-slot low-latency audio ring (40ms max cap; drops oldest if Wi-Fi stalls so audio never lags video!)
    private static final int AUDIO_CAP = 4;
    private static final int AUDIO_MASK = AUDIO_CAP - 1;
    private static final byte[][] AUDIO_BUFS = new byte[AUDIO_CAP][4096];
    private static final int[] AUDIO_LENS = new int[AUDIO_CAP];
    private static final boolean[] AUDIO_READY = new boolean[AUDIO_CAP];
    private static int audioReadIdx = 0;
    private static int audioWriteIdx = 0;

    private static volatile byte[] armedToken;
    private static volatile byte[] armedKeyC2S;
    private static volatile byte[] armedKeyS2C;
    private static volatile byte[] armedStartCfg;
    private static volatile long armedExpiryMs;

    private static volatile ServerSocket serverSocket;
    private static volatile Socket activeSocket;
    private static volatile OutputStream activeRawOut;
    private static volatile Thread activeTxThread;
    private static volatile Cipher txCipher;
    private static volatile SecretKeySpec txKeySpec;
    private static final byte[] txNonce = new byte[12];
    private static final byte[] txTypePrefix = new byte[1];
    private static byte[] txOutBuf = new byte[512 * 1024];
    private static long txSeq = 0;

    // Serialize apply and restore. A short connection must not leave a late refresh override.
    private static final java.util.concurrent.ExecutorService refreshWorker =
            java.util.concurrent.Executors.newSingleThreadExecutor(job -> {
                Thread thread = new Thread(job, "LanRemoteRefresh");
                thread.setDaemon(true);
                return thread;
            });
    private static volatile String savedMinRefreshRate = null;
    private static volatile boolean savedMinRefreshValid = false;

    static synchronized void ensureStarted(CommandListener listener) {
        if (serverSocket != null) return;
        try {
            ServerSocket srv = new ServerSocket(DIRECT_MEDIA_PORT);
            srv.setReuseAddress(true);
            serverSocket = srv;
            Thread acceptThread = new Thread(() -> acceptLoop(srv, listener), "LanRemoteDirectAccept");
            acceptThread.setDaemon(true);
            acceptThread.start();
            System.out.println("LanRemote DirectTransport listening on TCP " + DIRECT_MEDIA_PORT);
        } catch (Throwable err) {
            System.err.println("DirectTransport listen failed: " + err);
        }
    }

    static void armSession(byte[] token32, byte[] keyC2S, byte[] keyS2C, byte[] startCfg) {
        closeActiveClient();
        armedToken = token32;
        armedKeyC2S = keyC2S;
        armedKeyS2C = keyS2C;
        armedStartCfg = startCfg;
        armedExpiryMs = System.currentTimeMillis() + 12_000L;
    }

    static void disarmAndClose() {
        armedToken = null;
        armedKeyC2S = null;
        armedKeyS2C = null;
        armedStartCfg = null;
        closeActiveClient();
        restorePerformanceMode();
    }

    static boolean isConnected() {
        Socket s = activeSocket;
        return s != null && !s.isClosed() && activeRawOut != null;
    }

    static void enqueueControlReply(int type, byte[] payload, int length) {
        if (!isConnected()) return;
        synchronized (RING_LOCK) {
            if (type == 0x12) replies.removeIf(item -> item.type == 0x12);
            if (replies.size() >= 16) {
                if (type != MediaDatagrams.CONTROL) return;
                replies.removeLast();
            }
            replies.addLast(new Reply(type, payload, length));
            RING_LOCK.notifyAll();
        }
    }

    // No UDP traffic before a valid offer, return probe and confirmation on the original TCP channel.
    private static void mediaCommand(Socket owner, byte[] body, CommandListener listener) {
        if (body.length != 1 || activeSocket != owner) return;
        if (body[0] == 1 && udp == null) {
            try {
                MediaDatagrams pending = new MediaDatagrams(owner.getLocalAddress(), owner.getInetAddress());
                synchronized (TX_LOCK) {
                    if (owner != activeSocket) {
                        pending.close();
                        return;
                    }
                    udp = pending;
                }
                byte[] offer = pending.offer();
                enqueueControlReply(MediaDatagrams.CONTROL, offer, offer.length);
                Thread probe = new Thread(pending::verifyPeer, "LanRemoteUdpProbe");
                probe.setDaemon(true);
                probe.start();
            } catch (Exception unavailable) {
                System.out.println("Media remains on TCP");
            }
            return;
        }
        MediaDatagrams path = udp;
        if (path == null) return;
        if (body[0] == 2 && !path.ready()) {
            path.confirm();
            if (path.ready()) {
                enqueueControlReply(MediaDatagrams.CONTROL, body, 1);
            }
        } else if (body[0] == 0) {
            enqueueControlReply(MediaDatagrams.CONTROL, body, 1);
        } else if (body[0] == 3 && path.started()) {
            writerStalled.set(true);
            listener.onDirectCommand(0x08, new byte[0]);
        }
    }

    /**
     * Non-blocking 10ms PCM audio enqueue (drops oldest audio packet if >40ms queued so audio stays
     * razor-synced with video and NEVER blocks AudioRecord or video TX).
     */
    static void enqueueAudioFrame(byte[] payload, int length) {
        if (!isConnected() || length <= 0) return;
        synchronized (RING_LOCK) {
            if (AUDIO_READY[audioWriteIdx]) {
                audioReadIdx = (audioReadIdx + 1) & AUDIO_MASK;
            }
            if (AUDIO_BUFS[audioWriteIdx].length < length) {
                AUDIO_BUFS[audioWriteIdx] = new byte[Math.max(length, 4096)];
            }
            System.arraycopy(payload, 0, AUDIO_BUFS[audioWriteIdx], 0, length);
            AUDIO_LENS[audioWriteIdx] = length;
            AUDIO_READY[audioWriteIdx] = true;
            audioWriteIdx = (audioWriteIdx + 1) & AUDIO_MASK;
            RING_LOCK.notifyAll();
        }
    }

    // Caller owns RING_LOCK. Keep the configuration preceding a replacement sync frame.
    private static void discardPendingVideo(boolean keepConfig) {
        for (int i = 0; i < RING_CAP; ++i) {
            int tail = (ringWriteIdx - 1) & RING_MASK;
            TxSlot slot = VIDEO_SLOTS[tail];
            if (!slot.ready || (keepConfig && slot.isConfig)) break;
            slot.ready = false;
            ringWriteIdx = tail;
        }
    }

    /** Returns true if the encoder must skip the rest of this GOP and request a sync frame. */
    static boolean enqueueVideoFrame(
            int flags, int encW, int encH, int rotation, long ptsUs,
            ByteBuffer srcBuf, int offset, int size, boolean isConfig, boolean isKey) {
        if (!isConnected()) {
            return false;
        }
        long encodedUs = System.nanoTime() / 1000L;
        int totalLen = 14 + size;
        synchronized (RING_LOCK) {
            if (isConfig || (isKey && VIDEO_SLOTS[ringWriteIdx].ready)) {
                discardPendingVideo(!isConfig);
            }
            TxSlot slot = VIDEO_SLOTS[ringWriteIdx];
            if (slot.ready) {
                long deadline = System.nanoTime() + FRAME_WAIT_NS;
                while (slot.ready && isConnected()) {
                    long remaining = deadline - System.nanoTime();
                    if (remaining <= 0) break;
                    try {
                        RING_LOCK.wait(remaining / 1_000_000L, (int) (remaining % 1_000_000L));
                    } catch (InterruptedException interrupted) {
                        Thread.currentThread().interrupt();
                        break;
                    }
                }
                if (slot.ready) {
                    discardPendingVideo(true);
                    return true;
                }
            }
            if (!isConnected()) return false;
            if (slot.payload.length < totalLen) {
                slot.payload = new byte[Math.max(totalLen, slot.payload.length * 2)];
            }
            writeVideoHeader(slot.payload, flags, encW, encH, rotation, ptsUs);
            srcBuf.position(offset);
            srcBuf.limit(offset + size);
            srcBuf.get(slot.payload, 14, size);
            slot.type = PKT_VIDEO_FRAME;
            slot.ptsUs = isConfig ? 0 : ptsUs;
            slot.encodedUs = encodedUs;
            slot.isConfig = isConfig;
            slot.isKey = isKey;
            slot.length = totalLen;
            slot.ready = true;
            ringWriteIdx = (ringWriteIdx + 1) & RING_MASK;
            RING_LOCK.notifyAll();
        }
        return false;
    }

    private static long sendEncryptedNow(Socket owner, int type, byte[] payload, int length) {
        synchronized (TX_LOCK) {
            OutputStream out = activeRawOut;
            Cipher cipher = txCipher;
            SecretKeySpec spec = txKeySpec;
            if (activeSocket != owner || out == null || cipher == null || spec == null) {
                return -1L;
            }
            try {
                int needed = 4 + 1 + length + 32;
                if (txOutBuf.length < needed) {
                    txOutBuf = new byte[Math.max(needed, txOutBuf.length * 2)];
                }
                long seq = txSeq++;
                fillNonce(txNonce, seq);
                cipher.init(Cipher.ENCRYPT_MODE, spec, new GCMParameterSpec(128, txNonce));
                txTypePrefix[0] = (byte) type;
                int pos = 4;
                pos += cipher.update(txTypePrefix, 0, 1, txOutBuf, pos);
                pos += cipher.doFinal(payload, 0, length, txOutBuf, pos);
                int encLen = pos - 4;
                txOutBuf[0] = (byte) (encLen >>> 24);
                txOutBuf[1] = (byte) (encLen >>> 16);
                txOutBuf[2] = (byte) (encLen >>> 8);
                txOutBuf[3] = (byte) encLen;
                long t0 = System.nanoTime();
                out.write(txOutBuf, 0, pos);
                return (System.nanoTime() - t0) / 1_000_000L;
            } catch (Throwable err) {
                System.err.println("Direct TX stopped: " + err.getClass().getSimpleName() + " closed=" + !isConnected());
                closeActiveClient();
                return -1L;
            }
        }
    }

    private static void writeVideoHeader(byte[] dst, int flags, int encW, int encH, int rotation, long ptsUs) {
        dst[0] = (byte) flags;
        dst[1] = (byte) (encW >> 8);
        dst[2] = (byte) encW;
        dst[3] = (byte) (encH >> 8);
        dst[4] = (byte) encH;
        dst[5] = (byte) rotation;
        dst[6] = (byte) (ptsUs >>> 56);
        dst[7] = (byte) (ptsUs >>> 48);
        dst[8] = (byte) (ptsUs >>> 40);
        dst[9] = (byte) (ptsUs >>> 32);
        dst[10] = (byte) (ptsUs >>> 24);
        dst[11] = (byte) (ptsUs >>> 16);
        dst[12] = (byte) (ptsUs >>> 8);
        dst[13] = (byte) ptsUs;
    }

    private static void clearRing() {
        synchronized (RING_LOCK) {
            for (TxSlot s : VIDEO_SLOTS) {
                s.ready = false;
            }
            ringReadIdx = 0;
            ringWriteIdx = 0;
            replies.clear();
            for (int i = 0; i < AUDIO_CAP; i++) {
                AUDIO_READY[i] = false;
            }
            audioReadIdx = 0;
            audioWriteIdx = 0;
            RING_LOCK.notifyAll();
        }
    }

    private static void runDirectTxLoop(Socket ownerSock, CommandListener listener) {
        try {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
        } catch (Throwable ignored) {
        }
        FrameTimings timings = new FrameTimings();
        byte[] config = null;
        boolean awaitKey = false;
        long retryAt = 0;
        byte[] localCopy = new byte[256 * 1024];
        while (activeSocket == ownerSock && !ownerSock.isClosed()) {
            int type;
            int len;
            long ptsUs = 0;
            long encodedUs = 0;
            synchronized (RING_LOCK) {
                while (replies.isEmpty() && !AUDIO_READY[audioReadIdx] && !VIDEO_SLOTS[ringReadIdx].ready) {
                    if (activeSocket != ownerSock || ownerSock.isClosed()) {
                        return;
                    }
                    try {
                        RING_LOCK.wait(100);
                    } catch (InterruptedException ie) {
                        return;
                    }
                }
                if (!replies.isEmpty()) {
                    Reply reply = replies.removeFirst();
                    type = reply.type;
                    len = reply.data.length;
                    if (localCopy.length < len) localCopy = new byte[len];
                    System.arraycopy(reply.data, 0, localCopy, 0, len);
                } else if (AUDIO_READY[audioReadIdx]) {
                    type = PKT_AUDIO_FRAME;
                    len = AUDIO_LENS[audioReadIdx];
                    if (localCopy.length < len) {
                        localCopy = new byte[Math.max(len, localCopy.length * 2)];
                    }
                    System.arraycopy(AUDIO_BUFS[audioReadIdx], 0, localCopy, 0, len);
                    AUDIO_READY[audioReadIdx] = false;
                    audioReadIdx = (audioReadIdx + 1) & AUDIO_MASK;
                } else {
                    TxSlot slot = VIDEO_SLOTS[ringReadIdx];
                    type = slot.type;
                    len = slot.length;
                    ptsUs = slot.ptsUs;
                    encodedUs = slot.encodedUs;
                    // O(1) zero-copy buffer swap instead of copying 50-250KB on every video frame!
                    byte[] tmp = localCopy;
                    localCopy = slot.payload;
                    slot.payload = tmp;
                    slot.ready = false;
                    ringReadIdx = (ringReadIdx + 1) & RING_MASK;
                }
                RING_LOCK.notifyAll();
            }
            long startUs = System.nanoTime() / 1000L;
            if (ownerSock != activeSocket) return;
            MediaDatagrams path = udp;
            boolean video = type == PKT_VIDEO_FRAME;
            boolean isConfig = video && (localCopy[0] & 1) != 0;
            boolean isKey = video && (localCopy[0] & 2) != 0;
            if (isConfig) config = Arrays.copyOf(localCopy, len);
            boolean switchBack = type == MediaDatagrams.CONTROL && len == 1 && localCopy[0] == 0;
            if (path != null && path.started() && !switchBack) {
                try {
                    if (isConfig) {
                        awaitKey = true;
                        continue;
                    }
                    if (video || type == PKT_AUDIO_FRAME) {
                        if (video && awaitKey && !isKey) {
                            if (startUs >= retryAt) {
                                retryAt = startUs + 250_000L;
                                listener.onDirectCommand(0x08, new byte[0]);
                            }
                            continue;
                        }
                        path.send(type, localCopy, len, isKey ? config : null);
                        if (video) awaitKey = false;
                    } else {
                        if (type == 0x12) path.pulse();
                        if (sendEncryptedNow(ownerSock, type, localCopy, len) < 0) return;
                    }
                } catch (Exception unavailable) {
                    switchBack = true;
                }
            } else if (!switchBack) {
                if (sendEncryptedNow(ownerSock, type, localCopy, len) < 0) return;
                if (type == MediaDatagrams.CONTROL && len == 1 && localCopy[0] == 2
                        && path != null && path.ready()) {
                    path.start();
                    retryAt = startUs + 250_000L;
                    awaitKey = true;
                    listener.onDirectCommand(0x08, new byte[0]);
                }
            }
            if (switchBack) {
                if (path != null) path.close();
                synchronized (TX_LOCK) {
                    if (ownerSock != activeSocket) return;
                    udp = null;
                }
                if (sendEncryptedNow(ownerSock, MediaDatagrams.CONTROL, new byte[]{0}, 1) < 0) return;
                if (config != null && sendEncryptedNow(ownerSock, PKT_VIDEO_FRAME, config, config.length) < 0) return;
                listener.onDirectCommand(0x08, new byte[0]);
                continue;
            }
            if (ptsUs > 0) {
                long sentUs = System.nanoTime() / 1000L;
                slowWrite = sentUs - startUs >= 14_000L || startUs - encodedUs >= 16_000L;
                if (sentUs - startUs >= 32_000L || startUs - encodedUs >= 32_000L) {
                    writerStalled.set(true);
                }
                timings.record(ptsUs, encodedUs, startUs, sentUs);
            }
        }
    }

    private static final AtomicBoolean bgExemptApplied = new AtomicBoolean(false);

    /**
     * Grants full shell-level background survival exemptions to LanRemote (Doze whitelist, exempted
     * standby bucket, AppOps RUN_IN_BACKGROUND/RUN_ANY_IN_BACKGROUND/WAKE_LOCK/START_FOREGROUND,
     * Wi-Fi always-on) so ColorOS Hans & HyperOS Millet never freeze/kill the background host service.
     */
    static void ensureBackgroundExemptions() {
        if (!bgExemptApplied.compareAndSet(false, true)) return;
        Thread t = new Thread(() -> {
            try {
                String cmd = buildBackgroundExemptionCmd();
                runShellQuiet(cmd);
                System.out.println("LanRemote BackgroundGuard ACTIVE (exempted + appops + wifi_sleep_policy=2)");
            } catch (Throwable ignored) {
            }
        }, "LanRemoteBgExempt");
        t.setDaemon(true);
        t.start();
    }

    private static String buildBackgroundExemptionCmd() {
        StringBuilder cmd = new StringBuilder();
        cmd.append("settings put global wifi_sleep_policy 2 2>/dev/null");
        for (String pkg : new String[]{"org.lanremote.lanremote.dev", "org.lanremote.lanremote"}) {
            cmd.append("; dumpsys deviceidle whitelist +").append(pkg).append(" >/dev/null 2>&1");
            cmd.append("; am set-standby-bucket ").append(pkg).append(" exempted 2>/dev/null");
            cmd.append("; cmd appops set ").append(pkg).append(" RUN_IN_BACKGROUND allow 2>/dev/null");
            cmd.append("; cmd appops set ").append(pkg).append(" RUN_ANY_IN_BACKGROUND allow 2>/dev/null");
            cmd.append("; cmd appops set ").append(pkg).append(" WAKE_LOCK allow 2>/dev/null");
            cmd.append("; cmd appops set ").append(pkg).append(" START_FOREGROUND allow 2>/dev/null");
            cmd.append("; cmd appops set ").append(pkg).append(" 10008 allow 2>/dev/null");
            cmd.append("; cmd appops set ").append(pkg).append(" 10021 allow 2>/dev/null");
        }
        return cmd.toString();
    }

    static void boostPerformanceMode(int targetRefreshHz) {
        if (targetRefreshHz < 60) return;
        refreshWorker.execute(() -> {
            if (!savedMinRefreshValid) {
                String current = runShellRead("settings get system min_refresh_rate 2>/dev/null");
                if (!"null".equals(current) && !current.matches("[0-9]+(?:\\.[0-9]+)?")) return;
                savedMinRefreshRate = current;
                savedMinRefreshValid = true;
            }
            // Allow normal dynamic clocks. Background setup already ran at IPC connection.
            runShellQuiet("settings put system min_refresh_rate " + targetRefreshHz + " 2>/dev/null");
            String applied = runShellRead("settings get system min_refresh_rate 2>/dev/null");
            if (!applied.equals(Integer.toString(targetRefreshHz)) && !applied.equals(targetRefreshHz + ".0")) {
                if (applied.equals(savedMinRefreshRate)) savedMinRefreshValid = false;
                System.out.println("Mirror refresh floor not applied, using system scheduling");
            }
        });
    }

    static void restorePerformanceMode() {
        refreshWorker.execute(() -> {
            if (!savedMinRefreshValid) return;
            String command = "null".equals(savedMinRefreshRate)
                    ? "settings delete system min_refresh_rate"
                    : "settings put system min_refresh_rate " + savedMinRefreshRate;
            runShellQuiet(command + " 2>/dev/null");
            savedMinRefreshValid = false;
        });
    }
    private static void closeActiveClient() {
        Thread tx;
        synchronized (TX_LOCK) {
            if (udp != null) udp.close();
            udp = null;
            activeRawOut = null;
            txCipher = null;
            txKeySpec = null;
            Socket s = activeSocket;
            activeSocket = null;
            tx = activeTxThread;
            activeTxThread = null;
            if (s != null) {
                try { s.close(); } catch (Throwable ignored) {}
            }
        }
        clearRing();
        if (tx != null && tx != Thread.currentThread()) {
            tx.interrupt();
        }
    }

    private static void acceptLoop(ServerSocket srv, CommandListener listener) {
        while (!srv.isClosed()) {
            try {
                Socket sock = srv.accept();
                Thread worker = new Thread(() -> handleDirectClient(sock, listener), "LanRemoteDirectRx");
                worker.setDaemon(true);
                worker.setPriority(Thread.MAX_PRIORITY);
                worker.start();
            } catch (Throwable err) {
                if (srv.isClosed()) break;
            }
        }
    }

    private static void handleDirectClient(Socket sock, CommandListener listener) {
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY); } catch (Throwable ignored) {}
        boolean accepted = false;
        try {
            sock.setTcpNoDelay(true);
            // 256KB kernel send window lets 200KB 2880x1800 IDRs burst in 1 shot while RING_CAP=2 caps app queue!
            sock.setSendBufferSize(256 * 1024);
            sock.setReceiveBufferSize(256 * 1024);
            try { sock.setTrafficClass(0xB8); } catch (Throwable ignored) {}
            sock.setSoTimeout(5000);

            DataInputStream in = new DataInputStream(new BufferedInputStream(sock.getInputStream(), 32768));
            OutputStream rawOut = sock.getOutputStream();

            byte[] clientToken = new byte[32];
            in.readFully(clientToken);
            byte[] expected = armedToken;
            byte[] keyC2S = armedKeyC2S;
            byte[] keyS2C = armedKeyS2C;
            byte[] startCfg = armedStartCfg;
            if (expected == null || keyC2S == null || keyS2C == null
                    || System.currentTimeMillis() > armedExpiryMs
                    || !MessageDigest.isEqual(clientToken, expected)) {
                rawOut.write(1);
                rawOut.flush();
                sock.close();
                return;
            }
            armedToken = null;

            clearRing();
            slowWrite = false;
            writerStalled.set(false);
            synchronized (TX_LOCK) {
                closeActiveClient();
                activeSocket = sock;
                activeRawOut = rawOut;
                txCipher = Cipher.getInstance("AES/GCM/NoPadding");
                txKeySpec = new SecretKeySpec(keyS2C, "AES");
                txSeq = 0;
                Thread txWorker = new Thread(() -> runDirectTxLoop(sock, listener), "LanRemoteDirectTx");
                txWorker.setDaemon(true);
                txWorker.setPriority(Thread.MAX_PRIORITY);
                activeTxThread = txWorker;
                txWorker.start();
            }
            rawOut.write(0);
            rawOut.flush();
            sock.setSoTimeout(8000);
            accepted = true;
            System.out.println("LanRemote DirectTransport PC connected directly on TCP " + DIRECT_MEDIA_PORT);
            listener.onDirectConnected(startCfg);

            Cipher rxCipher = Cipher.getInstance("AES/GCM/NoPadding");
            SecretKeySpec rxSpec = new SecretKeySpec(keyC2S, "AES");
            byte[] rxNonce = new byte[12];
            byte[] rxEnc = new byte[4096];
            byte[] rxPlain = new byte[4096];
            long rxSeq = 0;

            while (!sock.isClosed() && activeSocket == sock) {
                int len;
                try {
                    len = in.readInt();
                } catch (EOFException eof) {
                    break;
                }
                if (len < 17 || len > 1024 * 1024) break;
                if (rxEnc.length < len) rxEnc = new byte[Math.max(len, rxEnc.length * 2)];
                in.readFully(rxEnc, 0, len);
                fillNonce(rxNonce, rxSeq++);
                rxCipher.init(Cipher.DECRYPT_MODE, rxSpec, new GCMParameterSpec(128, rxNonce));
                if (rxPlain.length < len) rxPlain = new byte[Math.max(len, rxPlain.length * 2)];
                int plainLen = rxCipher.doFinal(rxEnc, 0, len, rxPlain, 0);
                if (plainLen < 1) continue;
                int type = rxPlain[0] & 0xFF;
                byte[] body = new byte[plainLen - 1];
                if (plainLen > 1) {
                    System.arraycopy(rxPlain, 1, body, 0, plainLen - 1);
                }
                if (type == MediaDatagrams.CONTROL) mediaCommand(sock, body, listener);
                else listener.onDirectCommand(type, body);
            }
        } catch (Throwable err) {
            if (accepted) {
                System.err.println("Direct RX stopped: " + err.getClass().getSimpleName()
                        + " localClose=" + sock.isClosed() + " active=" + (activeSocket == sock));
            }
        } finally {
            if (accepted) {
                if (activeSocket == sock) {
                    closeActiveClient();
                    listener.onDirectDisconnected();
                }
            } else {
                try { sock.close(); } catch (Throwable ignored) {}
            }
        }
    }

    private static void fillNonce(byte[] buf, long seq) {
        buf[0] = 0; buf[1] = 0; buf[2] = 0; buf[3] = 0;
        buf[4] = (byte) (seq >>> 56);
        buf[5] = (byte) (seq >>> 48);
        buf[6] = (byte) (seq >>> 40);
        buf[7] = (byte) (seq >>> 32);
        buf[8] = (byte) (seq >>> 24);
        buf[9] = (byte) (seq >>> 16);
        buf[10] = (byte) (seq >>> 8);
        buf[11] = (byte) seq;
    }

    private static void runShellQuiet(String cmd) {
        try {
            java.lang.Process p = Runtime.getRuntime().exec(new String[]{"sh", "-c", cmd});
            p.waitFor();
        } catch (Throwable ignored) {
        }
    }

    private static String runShellRead(String cmd) {
        try {
            java.lang.Process p = Runtime.getRuntime().exec(new String[]{"sh", "-c", cmd});
            byte[] buf = new byte[256];
            int n = p.getInputStream().read(buf);
            p.waitFor();
            if (n > 0) {
                return new String(buf, 0, n).trim();
            }
        } catch (Throwable ignored) {
        }
        return "";
    }
}
