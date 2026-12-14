package org.lanremote.phonehost.daemon;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Process;
import android.os.SystemClock;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.net.InetAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Standalone shell-privileged daemon (runs via app_process).
 * Bridges true screen-off display capture (H.265/H.264) and input injection
 * exclusively over a local abstract Unix socket to the LanRemote Android app.
 */
public final class PhoneDaemonMain {
    private static final int DEFAULT_IPC_PORT = 45866;

    private static final int CMD_START_STREAM = 0x01;
    private static final int CMD_STOP_STREAM = 0x02;
    private static final int CMD_SET_POWER = 0x03;
    private static final int CMD_TOUCH = 0x04;
    private static final int CMD_KEY = 0x05;
    private static final int CMD_SCROLL = 0x06;
    private static final int CMD_CLIPBOARD = 0x07;
    private static final int CMD_KEYFRAME = 0x08;
    private static final int CMD_PING = 0x09;
    private static final int CMD_TEXT = 0x0A;
    private static final int CMD_BIND_DIRECT = 0x0B;
    private static final int CMD_UNBIND_DIRECT = 0x0C;

    private static final int PKT_HELLO = 0x10;
    private static final int PKT_VIDEO_FRAME = 0x11;
    private static final int PKT_PONG = 0x12;
    private static final int PKT_ERROR = 0x13;
    private static final int PKT_DIRECT_READY = 0x14;

    private static final Object WRITE_LOCK = new Object();
    private static volatile boolean screenOffActive = false;
    private static volatile boolean streaming = false;
    private static volatile int activeDisplayW = 1080;
    private static volatile int activeDisplayH = 2400;
    private static volatile int activeRotation = 0;
    private static volatile int activeEncW = 1080;
    private static volatile int activeEncH = 2400;
    private static volatile MediaCodec activeCodec;
    private static volatile DisplayBridge.CaptureDisplay activeCapture;
    private static volatile Thread encoderThread;
    private static volatile long touchDownTime = 0;

    public static void main(String[] args) {
        int ipcPort = DEFAULT_IPC_PORT;
        if (args != null && args.length > 0 && !args[0].isEmpty()) {
            try {
                int parsed = Integer.parseInt(args[0]);
                if (parsed > 1024 && parsed <= 65535) {
                    ipcPort = parsed;
                }
            } catch (NumberFormatException ignored) {
            }
        }
        final boolean benchOnly = args != null && args.length > 0 && "--bench".equals(args[0]);
        if (benchOnly) {
            runHardwareBench();
            System.exit(0);
            return;
        }
        final boolean probeOnly = args != null && args.length > 0 && "--probe".equals(args[0]);
        if (probeOnly) {
            DisplayBridge.DisplayMetricsInfo info = DisplayBridge.getDisplayInfo();
            int tokens = DisplayBridge.getPhysicalDisplayTokens().length;
            System.out.println("LR_PHONE_DAEMON_PROBE ok=1 w=" + info.width + " h=" + info.height
                    + " rot=" + info.rotation + " dpi=" + info.densityDpi + " powerTokens=" + tokens);
            System.exit(0);
            return;
        }

        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            DirectTransport.disarmAndClose();
            stopStreamAndRestorePower();
        }));

        DirectTransport.ensureStarted(new DirectTransport.CommandListener() {
            @Override
            public void onDirectConnected(byte[] initialStartCfg) {
                if (initialStartCfg != null && initialStartCfg.length >= 8) {
                    try {
                        handleCommand(CMD_START_STREAM, initialStartCfg, null);
                    } catch (Throwable ignored) {
                    }
                }
            }

            @Override
            public void onDirectCommand(int type, byte[] body) {
                try {
                    handleCommand(type, body, null);
                } catch (Throwable ignored) {
                }
            }

            @Override
            public void onDirectDisconnected() {
                stopStreamAndRestorePower();
            }
        });

        System.out.println("LanRemote PhoneDaemon started, connecting to 127.0.0.1:" + ipcPort);
        String lastErr = "";
        while (true) {
            try (Socket socket = new Socket(InetAddress.getByName("127.0.0.1"), ipcPort)) {
                socket.setTcpNoDelay(true);
                socket.setSendBufferSize(256 * 1024);
                socket.setReceiveBufferSize(256 * 1024);
                lastErr = "";
                System.out.println("LanRemote PhoneDaemon connected to app on 127.0.0.1:" + ipcPort);
                handleAppConnection(socket);
            } catch (Throwable err) {
                String errKey = err.getClass().getSimpleName();
                if (!errKey.equals(lastErr)) {
                    lastErr = errKey;
                    System.err.println("LanRemote PhoneDaemon IPC retry: " + errKey + ": " + err.getMessage());
                }
                stopStreamAndRestorePower();
                try {
                    Thread.sleep(500);
                } catch (InterruptedException ie) {
                    break;
                }
            }
        }
    }

    private static void handleAppConnection(Socket socket) throws IOException {
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY); } catch (Throwable ignored) {}
        DataInputStream in = new DataInputStream(new BufferedInputStream(socket.getInputStream(), 32768));
        DataOutputStream out = new DataOutputStream(new BufferedOutputStream(socket.getOutputStream(), 262144));

        DisplayBridge.DisplayMetricsInfo info = DisplayBridge.getDisplayInfo();
        activeDisplayW = info.width;
        activeDisplayH = info.height;
        activeRotation = info.rotation;
        boolean powerSupported = DisplayBridge.getPhysicalDisplayTokens().length > 0;
        sendPacket(out, PKT_HELLO, new byte[]{
                (byte) (info.width >> 8), (byte) info.width,
                (byte) (info.height >> 8), (byte) info.height,
                (byte) (powerSupported ? 1 : 0)
        });

        try {
            while (true) {
                int type = in.readUnsignedByte();
                int len = in.readInt();
                if (len < 0 || len > 1024 * 1024) {
                    throw new IOException("Invalid IPC packet length: " + len);
                }
                byte[] body = new byte[len];
                in.readFully(body);
                handleCommand(type, body, out);
            }
        } catch (EOFException ignored) {
        } finally {
            stopStreamAndRestorePower();
        }
    }

    private static void handleCommand(int type, byte[] body, DataOutputStream out) throws IOException {
        switch (type) {
            case CMD_START_STREAM: {
                if (body.length < 8) {
                    return;
                }
                int maxDim = ((body[0] & 0xFF) << 8) | (body[1] & 0xFF);
                int fps = Math.max(15, Math.min(144, body[2] & 0xFF));
                int bitrateKbps = ((body[3] & 0xFF) << 16) | ((body[4] & 0xFF) << 8) | (body[5] & 0xFF);
                boolean preferHevc = (body[6] & 0xFF) != 0;
                boolean startScreenOff = (body[7] & 0xFF) != 0;
                startStream(maxDim, fps, bitrateKbps, preferHevc, startScreenOff, out);
                break;
            }
            case CMD_STOP_STREAM:
                DirectTransport.disarmAndClose();
                stopStreamAndRestorePower();
                break;
            case CMD_BIND_DIRECT: {
                if (body.length >= 104) {
                    byte[] token = new byte[32];
                    byte[] kC2S = new byte[32];
                    byte[] kS2C = new byte[32];
                    byte[] cfg = new byte[8];
                    System.arraycopy(body, 0, token, 0, 32);
                    System.arraycopy(body, 32, kC2S, 0, 32);
                    System.arraycopy(body, 64, kS2C, 0, 32);
                    System.arraycopy(body, 96, cfg, 0, 8);
                    DirectTransport.armSession(token, kC2S, kS2C, cfg);
                    if (out != null) {
                        sendPacket(out, PKT_DIRECT_READY, new byte[]{
                                (byte) (DirectTransport.DIRECT_MEDIA_PORT >> 8),
                                (byte) (DirectTransport.DIRECT_MEDIA_PORT & 0xFF)
                        });
                    }
                }
                break;
            }
            case CMD_UNBIND_DIRECT:
                DirectTransport.disarmAndClose();
                stopStreamAndRestorePower();
                break;
            case CMD_SET_POWER: {
                boolean on = body.length > 0 && body[0] != 0;
                boolean changed = DisplayBridge.setScreenPowerMode(on);
                if (changed) {
                    screenOffActive = !on;
                }
                sendOutbound(out, PKT_PONG, new byte[]{(byte) (screenOffActive ? 1 : 0)}, 1);
                break;
            }
            case CMD_TOUCH: {
                if (body.length < 6) {
                    return;
                }
                int action = body[0] & 0xFF;
                int pointerId = body[1] & 0xFF;
                int normX = ((body[2] & 0xFF) << 8) | (body[3] & 0xFF);
                int normY = ((body[4] & 0xFF) << 8) | (body[5] & 0xFF);
                float x = (normX / 65535.0f) * activeDisplayW;
                float y = (normY / 65535.0f) * activeDisplayH;
                if (action == MotionEvent.ACTION_DOWN) {
                    touchDownTime = SystemClock.uptimeMillis();
                }
                DisplayBridge.injectTouch(action, pointerId, x, y, touchDownTime);
                break;
            }
            case CMD_KEY: {
                if (body.length < 4) {
                    return;
                }
                int keyCode = ((body[0] & 0xFF) << 8) | (body[1] & 0xFF);
                int action = body[2] & 0xFF;
                int meta = body[3] & 0xFF;
                if (action == 2) {
                    DisplayBridge.injectKey(keyCode, KeyEvent.ACTION_DOWN, meta);
                    DisplayBridge.injectKey(keyCode, KeyEvent.ACTION_UP, meta);
                } else {
                    DisplayBridge.injectKey(keyCode, action, meta);
                }
                break;
            }
            case CMD_SCROLL: {
                if (body.length < 6) {
                    return;
                }
                int normX = ((body[0] & 0xFF) << 8) | (body[1] & 0xFF);
                int normY = ((body[2] & 0xFF) << 8) | (body[3] & 0xFF);
                short deltaY = (short) (((body[4] & 0xFF) << 8) | (body[5] & 0xFF));
                float x = (normX / 65535.0f) * activeDisplayW;
                float y = (normY / 65535.0f) * activeDisplayH;
                DisplayBridge.injectScroll(x, y, deltaY / 120.0f);
                break;
            }
            case CMD_CLIPBOARD: {
                String text = new String(body, StandardCharsets.UTF_8);
                DisplayBridge.setClipboardText(text);
                break;
            }
            case CMD_TEXT: {
                String text = new String(body, StandardCharsets.UTF_8);
                DisplayBridge.setClipboardText(text);
                DisplayBridge.injectKey(KeyEvent.KEYCODE_V, KeyEvent.ACTION_DOWN, KeyEvent.META_CTRL_ON);
                DisplayBridge.injectKey(KeyEvent.KEYCODE_V, KeyEvent.ACTION_UP, KeyEvent.META_CTRL_ON);
                break;
            }
            case CMD_KEYFRAME:
                requestKeyframe();
                break;
            case CMD_PING:
                sendOutbound(out, PKT_PONG, new byte[]{(byte) (screenOffActive ? 1 : 0)}, 1);
                break;
            default:
                break;
        }
    }

    private static void requestKeyframe() {
        MediaCodec codec = activeCodec;
        if (codec != null) {
            try {
                Bundle params = new Bundle();
                params.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
                codec.setParameters(params);
            } catch (Throwable ignored) {
            }
        }
    }

    private static synchronized void startStream(
            int maxDim, int fps, int bitrateKbps, boolean preferHevc, boolean startScreenOff,
            DataOutputStream out) {
        stopStreamOnly();
        streaming = true;
        Thread worker = new Thread(() -> runEncoderLoop(maxDim, fps, bitrateKbps, preferHevc, startScreenOff, out),
                "LanRemotePhoneEncoder");
        encoderThread = worker;
        worker.start();
    }

    private static void runEncoderLoop(
            int maxDim, int fps, int bitrateKbps, boolean preferHevc, boolean startScreenOff,
            DataOutputStream out) {
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY); } catch (Throwable ignored) {}
        boolean firstStart = true;
        while (streaming) {
            DisplayBridge.DisplayMetricsInfo info = DisplayBridge.getDisplayInfo();
            activeDisplayW = info.width;
            activeDisplayH = info.height;
            activeRotation = info.rotation;

            int targetFps = fps > 0 ? Math.min(fps, Math.max(60, info.refreshRate)) : Math.max(60, Math.min(144, info.refreshRate));
            // Active session performance boost: fixed CPU/GPU clocks + lock min_refresh_rate so LTPO never drops to 60Hz!
            DirectTransport.boostPerformanceMode(targetFps);
            // Always 1:1 true native physical resolution (never downscale to 1080p/2K!)
            int encW = Math.max(320, info.width & ~7);
            int encH = Math.max(320, info.height & ~7);
            activeEncW = encW;
            activeEncH = encH;

            MediaCodec codec = null;
            DisplayBridge.CaptureDisplay capture = null;
            int codecId = preferHevc ? 2 : 1;
            int bitrateBps = Math.max(4000, bitrateKbps) * 1000;
            try {
                String mime = preferHevc ? MediaFormat.MIMETYPE_VIDEO_HEVC : MediaFormat.MIMETYPE_VIDEO_AVC;
                try {
                    codec = createEncoder(mime, encW, encH, targetFps, bitrateBps);
                } catch (Throwable primaryErr) {
                    if (preferHevc) {
                        codecId = 1;
                        try {
                            codec = createEncoder(MediaFormat.MIMETYPE_VIDEO_AVC, encW, encH, targetFps, bitrateBps);
                        } catch (Throwable avcErr) {
                            // Hardware encoder rejected native size -> safe fallback to 2560 longest edge
                            int longest = Math.max(encW, encH);
                            if (longest > 2560) {
                                double s = 2560.0 / longest;
                                encW = Math.max(320, ((int) Math.round(encW * s)) & ~7);
                                encH = Math.max(320, ((int) Math.round(encH * s)) & ~7);
                                activeEncW = encW;
                                activeEncH = encH;
                                codecId = 2;
                                codec = createEncoder(MediaFormat.MIMETYPE_VIDEO_HEVC, encW, encH, targetFps, bitrateBps);
                            } else {
                                throw avcErr;
                            }
                        }
                    } else {
                        throw primaryErr;
                    }
                }
                Surface inputSurface = codec.createInputSurface();
                codec.start();
                activeCodec = codec;
                capture = DisplayBridge.createCaptureDisplay(info.width, info.height, encW, encH, info.densityDpi, inputSurface);
                activeCapture = capture;

                if (firstStart && startScreenOff) {
                    firstStart = false;
                    if (DisplayBridge.setScreenPowerMode(false)) {
                        screenOffActive = true;
                    }
                }

                // Background orientation watcher so DisplayManager IPC never stalls encoder frame dequeue
                final AtomicBoolean orientationChanged = new AtomicBoolean(false);
                final int watchRot = activeRotation;
                final int watchW = activeDisplayW;
                final int watchH = activeDisplayH;
                Thread rotWatcher = new Thread(() -> {
                    while (streaming && !orientationChanged.get()) {
                        try {
                            Thread.sleep(600);
                        } catch (InterruptedException ie) {
                            break;
                        }
                        if (!streaming) break;
                        DisplayBridge.DisplayMetricsInfo cur = DisplayBridge.getDisplayInfo();
                        if (cur.rotation != watchRot || cur.width != watchW || cur.height != watchH) {
                            orientationChanged.set(true);
                            break;
                        }
                    }
                }, "LanRemotePhoneRotWatch");
                rotWatcher.setDaemon(true);
                rotWatcher.start();

                MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();
                byte[] reusableFrame = new byte[256 * 1024];
                boolean waitingForIdr = false;
                while (streaming && !orientationChanged.get()) {
                    int idx = codec.dequeueOutputBuffer(bi, 16000);
                    if (idx >= 0) {
                        try {
                            ByteBuffer buf = codec.getOutputBuffer(idx);
                            if (buf != null && bi.size > 0) {
                                boolean isConfig = (bi.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0;
                                boolean isKey = (bi.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0;
                                // Clean GOP guard: never emit broken P-frames after a Wi-Fi stall -> 0% artifacts!
                                if (waitingForIdr && !isConfig && !isKey) {
                                    continue;
                                }
                                if (isKey) {
                                    waitingForIdr = false;
                                }
                                int totalLen = 14 + bi.size;
                                if (reusableFrame.length < totalLen) {
                                    reusableFrame = new byte[Math.max(totalLen, reusableFrame.length * 2)];
                                }
                                buf.position(bi.offset);
                                buf.limit(bi.offset + bi.size);
                                int flags = 0;
                                if (isConfig) flags |= 1;
                                if (isKey) flags |= 2;
                                if (codecId == 2) flags |= 4;
                                if (screenOffActive) flags |= 8;
                                reusableFrame[0] = (byte) flags;
                                reusableFrame[1] = (byte) (encW >> 8);
                                reusableFrame[2] = (byte) encW;
                                reusableFrame[3] = (byte) (encH >> 8);
                                reusableFrame[4] = (byte) encH;
                                reusableFrame[5] = (byte) activeRotation;
                                long pts = bi.presentationTimeUs;
                                for (int i = 0; i < 8; i++) {
                                    reusableFrame[6 + i] = (byte) (pts >> (56 - i * 8));
                                }
                                buf.get(reusableFrame, 14, bi.size);
                                long writeMs = sendOutbound(out, PKT_VIDEO_FRAME, reusableFrame, totalLen);
                                if (writeMs > 85 && !isConfig) {
                                    // Momentary Wi-Fi stall detected: cleanly request a fresh IDR instead of building lag!
                                    waitingForIdr = true;
                                    requestKeyframe();
                                }
                            }
                        } finally {
                            codec.releaseOutputBuffer(idx, false);
                        }
                    }
                }
                rotWatcher.interrupt();
            } catch (Throwable err) {
                try {
                    String msg = err.getMessage() != null ? err.getMessage() : err.getClass().getSimpleName();
                    sendPacket(out, PKT_ERROR, msg.getBytes(StandardCharsets.UTF_8));
                } catch (Throwable ignored) {
                }
                streaming = false;
            } finally {
                activeCodec = null;
                activeCapture = null;
                if (capture != null) {
                    capture.close();
                }
                if (codec != null) {
                    try {
                        codec.stop();
                    } catch (Throwable ignored) {
                    }
                    try {
                        codec.release();
                    } catch (Throwable ignored) {
                    }
                }
            }
        }
    }

    private static String pickHardwareEncoderName(String mime) {
        try {
            MediaCodecList list = new MediaCodecList(MediaCodecList.REGULAR_CODECS);
            String fallback = null;
            for (MediaCodecInfo info : list.getCodecInfos()) {
                if (!info.isEncoder()) continue;
                boolean matches = false;
                for (String t : info.getSupportedTypes()) {
                    if (t.equalsIgnoreCase(mime)) {
                        matches = true;
                        break;
                    }
                }
                if (!matches) continue;
                String name = info.getName();
                boolean hw = info.isHardwareAccelerated() && !info.isSoftwareOnly();
                // Skip .cq (constant-quality photo encoder) which is capped to 20fps on Qualcomm!
                if (name.endsWith(".cq")) continue;
                if (hw) {
                    if (name.contains("low_latency")) return name;
                    if (fallback == null) fallback = name;
                }
            }
            return fallback;
        } catch (Throwable ignored) {
            return null;
        }
    }

    private static void runHardwareBench() {
        DisplayBridge.DisplayMetricsInfo info = DisplayBridge.getDisplayInfo();
        int encW = Math.max(320, info.width & ~7);
        int encH = Math.max(320, info.height & ~7);
        System.out.println("BENCH display=" + info.width + "x" + info.height + " hz=" + info.refreshRate
                + " enc=" + encW + "x" + encH);
        for (String mime : new String[]{MediaFormat.MIMETYPE_VIDEO_HEVC, MediaFormat.MIMETYPE_VIDEO_AVC}) {
            String hwName = pickHardwareEncoderName(mime);
            System.out.println("BENCH mime=" + mime + " hwEncoder=" + hwName);
            MediaCodec codec = null;
            DisplayBridge.CaptureDisplay cap = null;
            try {
                codec = createEncoder(mime, encW, encH, info.refreshRate, 20_000_000);
                String actualName = codec.getName();
                boolean isHw = codec.getCodecInfo().isHardwareAccelerated();
                Surface surf = codec.createInputSurface();
                codec.start();
                cap = DisplayBridge.createCaptureDisplay(info.width, info.height, encW, encH, info.densityDpi, surf);
                MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();
                long startNs = System.nanoTime();
                long endNs = startNs + 2_000_000_000L;
                int frames = 0;
                long totalBytes = 0;
                long maxGapUs = 0;
                long prevNs = 0;
                while (System.nanoTime() < endNs) {
                    int idx = codec.dequeueOutputBuffer(bi, 10000);
                    if (idx >= 0) {
                        long nowNs = System.nanoTime();
                        if ((bi.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0 && bi.size > 0) {
                            frames++;
                            totalBytes += bi.size;
                            if (prevNs != 0) {
                                long gap = (nowNs - prevNs) / 1000L;
                                if (gap > maxGapUs) maxGapUs = gap;
                            }
                            prevNs = nowNs;
                        }
                        codec.releaseOutputBuffer(idx, false);
                    }
                }
                double sec = (System.nanoTime() - startNs) / 1e9;
                System.out.println(String.format(
                        "BENCH RESULT mime=%s actual=%s hw=%s frames=%d fps=%.1f mbps=%.2f maxGap=%.1fms",
                        mime, actualName, isHw, frames, frames / sec, (totalBytes * 8.0) / (sec * 1e6),
                        maxGapUs / 1000.0));
            } catch (Throwable err) {
                System.out.println("BENCH ERR mime=" + mime + ": " + err);
            } finally {
                if (cap != null) cap.close();
                if (codec != null) {
                    try { codec.stop(); } catch (Throwable ignored) {}
                    try { codec.release(); } catch (Throwable ignored) {}
                }
            }
        }
    }

    private static MediaCodec createEncoder(String mime, int w, int h, int fps, int bitrateBps) throws IOException {
        String hwName = pickHardwareEncoderName(mime);
        boolean isMtk = hwName != null && hwName.contains("mtk");
        MediaFormat fmt = MediaFormat.createVideoFormat(mime, w, h);
        fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        fmt.setInteger(MediaFormat.KEY_BIT_RATE, bitrateBps);
        fmt.setInteger(MediaFormat.KEY_FRAME_RATE, fps);
        fmt.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2);
        // 60Hz static floor (16.6ms) keeps display snappy while moving content runs at full 120-144Hz
        fmt.setInteger(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 16666);
        try {
            // Zero B-frames + Android 11+ official KEY_LOW_LATENCY + Qualcomm/MTK ultra-low-latency vendor hints
            fmt.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
            fmt.setInteger(MediaFormat.KEY_OPERATING_RATE, Math.max(fps, 144));
            fmt.setInteger(MediaFormat.KEY_PRIORITY, 0);
            fmt.setInteger("low-latency", 1);
            fmt.setInteger(MediaFormat.KEY_LATENCY, 1);
            fmt.setInteger("vendor.qti-ext-enc-low-latency.enable", 1);
            fmt.setInteger("vendor.low-latency.enable", 1);
            // MediaTek VBR explodes to 62Mbps under high operating-rate and chokes Wi-Fi -> use CBR on MTK!
            fmt.setInteger(MediaFormat.KEY_BITRATE_MODE, isMtk
                    ? MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR
                    : MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR);
        } catch (Throwable ignored) {
        }
        MediaCodec codec = hwName != null ? MediaCodec.createByCodecName(hwName) : MediaCodec.createEncoderByType(mime);
        try {
            codec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        } catch (Throwable strictErr) {
            // Fallback without vendor keys if strict codec rejects them
            MediaFormat clean = MediaFormat.createVideoFormat(mime, w, h);
            clean.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
            clean.setInteger(MediaFormat.KEY_BIT_RATE, bitrateBps);
            clean.setInteger(MediaFormat.KEY_FRAME_RATE, fps);
            clean.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2);
            clean.setInteger(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 16666);
            try {
                clean.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
                clean.setInteger(MediaFormat.KEY_PRIORITY, 0);
                clean.setInteger("low-latency", 1);
            } catch (Throwable ignored) {
            }
            codec.configure(clean, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        }
        System.out.println("LanRemote PhoneDaemon encoder=" + codec.getName()
                + " hw=" + codec.getCodecInfo().isHardwareAccelerated()
                + " " + w + "x" + h + "@" + fps + "fps");
        return codec;
    }

    private static synchronized void stopStreamOnly() {
        streaming = false;
        Thread worker = encoderThread;
        encoderThread = null;
        if (worker != null && worker != Thread.currentThread()) {
            try {
                worker.join(1500);
            } catch (InterruptedException ignored) {
            }
        }
    }

    private static synchronized void stopStreamAndRestorePower() {
        stopStreamOnly();
        if (screenOffActive) {
            DisplayBridge.setScreenPowerMode(true);
            screenOffActive = false;
        }
        DirectTransport.restorePerformanceMode();
    }

    private static long sendOutbound(DataOutputStream fallbackOut, int type, byte[] payload, int length) throws IOException {
        if (DirectTransport.isConnected()) {
            return DirectTransport.sendEncryptedSlice(type, payload, length);
        }
        if (fallbackOut != null) {
            long t0 = System.nanoTime();
            sendPacketSlice(fallbackOut, type, payload, length);
            return (System.nanoTime() - t0) / 1_000_000L;
        }
        return -1L;
    }

    private static void sendPacket(DataOutputStream out, int type, byte[] payload) throws IOException {
        sendPacketSlice(out, type, payload, payload.length);
    }

    private static void sendPacketSlice(DataOutputStream out, int type, byte[] payload, int length) throws IOException {
        synchronized (WRITE_LOCK) {
            out.writeByte(type);
            out.writeInt(length);
            out.write(payload, 0, length);
            out.flush();
        }
    }
}
