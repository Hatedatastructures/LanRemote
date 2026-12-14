package org.lanremote.phonehost.daemon;

import android.os.Process;
import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.OutputStream;
import java.net.ServerSocket;
import java.net.Socket;
import java.security.MessageDigest;
import java.util.concurrent.atomic.AtomicBoolean;
import javax.crypto.Cipher;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * Direct shell-process encrypted media & input transport (TCP 45867) + active session resource scheduler.
 * Eliminates loopback TCP 45866 and second-process hops completely for video frames and touch injection,
 * while strictly keeping ECDH authentication & user approval inside PhoneHostService (TCP 45865).
 */
final class DirectTransport {
    static final int DIRECT_MEDIA_PORT = 45867;

    interface CommandListener {
        void onDirectConnected(byte[] initialStartCfg);
        void onDirectCommand(int type, byte[] body);
        void onDirectDisconnected();
    }

    private static final Object TX_LOCK = new Object();
    private static volatile byte[] armedToken;
    private static volatile byte[] armedKeyC2S;
    private static volatile byte[] armedKeyS2C;
    private static volatile byte[] armedStartCfg;
    private static volatile long armedExpiryMs;

    private static volatile ServerSocket serverSocket;
    private static volatile Socket activeSocket;
    private static volatile OutputStream activeRawOut;
    private static volatile Cipher txCipher;
    private static volatile SecretKeySpec txKeySpec;
    private static final byte[] txNonce = new byte[12];
    private static final byte[] txTypePrefix = new byte[1];
    private static byte[] txOutBuf = new byte[512 * 1024];
    private static long txSeq = 0;

    private static final AtomicBoolean perfBoostActive = new AtomicBoolean(false);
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

    /**
     * Zero-allocation direct AES-256-GCM encrypted write straight from MediaCodec buffer to PC socket.
     * Returns elapsed write time in ms (or -1 if disconnected/error) so caller can trigger clean IDR recovery on Wi-Fi stall.
     */
    static long sendEncryptedSlice(int type, byte[] payload, int length) {
        synchronized (TX_LOCK) {
            OutputStream out = activeRawOut;
            Cipher cipher = txCipher;
            SecretKeySpec spec = txKeySpec;
            if (out == null || cipher == null || spec == null) {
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
                closeActiveClient();
                return -1L;
            }
        }
    }

    static void boostPerformanceMode(int targetRefreshHz) {
        if (!perfBoostActive.compareAndSet(false, true)) {
            if (targetRefreshHz >= 60) {
                runShellQuiet("settings put system min_refresh_rate " + targetRefreshHz);
            }
            return;
        }
        try {
            String curMin = runShellRead("settings get system min_refresh_rate");
            savedMinRefreshRate = curMin;
            savedMinRefreshValid = true;
            // Lock CPU/GPU/VPU clocks (forbid frequency throttling) + exempt app from Doze/AppStandby + keep Wi-Fi awake
            runShellQuiet("cmd power set-fixed-performance-mode-enabled true");
            runShellQuiet("settings put global wifi_sleep_policy 2");
            runShellQuiet("dumpsys deviceidle whitelist +org.lanremote.lanremote.dev");
            runShellQuiet("dumpsys deviceidle whitelist +org.lanremote.lanremote");
            runShellQuiet("am set-standby-bucket org.lanremote.lanremote.dev active");
            runShellQuiet("am set-standby-bucket org.lanremote.lanremote active");
            if (targetRefreshHz >= 60) {
                // Prevent HyperOS/ColorOS LTPO from dropping display to 60Hz during remote injected touch!
                runShellQuiet("settings put system min_refresh_rate " + targetRefreshHz);
            }
            System.out.println("LanRemote PerformanceGuard ACTIVE (fixed-perf=true, min_rr=" + targetRefreshHz + "Hz)");
        } catch (Throwable ignored) {
        }
    }

    static void restorePerformanceMode() {
        if (!perfBoostActive.compareAndSet(true, false)) return;
        try {
            runShellQuiet("cmd power set-fixed-performance-mode-enabled false");
            if (savedMinRefreshValid) {
                String orig = savedMinRefreshRate;
                if (orig == null || orig.isEmpty() || "null".equalsIgnoreCase(orig)) {
                    runShellQuiet("settings delete system min_refresh_rate");
                } else {
                    runShellQuiet("settings put system min_refresh_rate " + orig);
                }
            }
            System.out.println("LanRemote PerformanceGuard RESTORED");
        } catch (Throwable ignored) {
        }
    }

    private static void closeActiveClient() {
        synchronized (TX_LOCK) {
            activeRawOut = null;
            txCipher = null;
            txKeySpec = null;
            Socket s = activeSocket;
            activeSocket = null;
            if (s != null) {
                try { s.close(); } catch (Throwable ignored) {}
            }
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
            sock.setSendBufferSize(256 * 1024);
            sock.setReceiveBufferSize(256 * 1024);
            try { sock.setTrafficClass(0x10); } catch (Throwable ignored) {}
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
                rawOut.write(1); // Rejected
                rawOut.flush();
                sock.close();
                return;
            }
            // Single-use token consumed immediately
            armedToken = null;

            synchronized (TX_LOCK) {
                closeActiveClient();
                activeSocket = sock;
                activeRawOut = rawOut;
                txCipher = Cipher.getInstance("AES/GCM/NoPadding");
                txKeySpec = new SecretKeySpec(keyS2C, "AES");
                txSeq = 0;
            }
            rawOut.write(0); // Direct channel ready!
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
                listener.onDirectCommand(type, body);
            }
        } catch (Throwable ignored) {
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
