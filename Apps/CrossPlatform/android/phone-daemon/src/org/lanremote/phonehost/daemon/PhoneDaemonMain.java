package org.lanremote.phonehost.daemon;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Process;
import android.os.SystemClock;
import android.view.Display;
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
    private static final int CMD_START_VIRTUAL = 0x0D;
    private static final int CMD_LIST_APPS = 0x0E;
    private static final int CMD_LAUNCH_APP = 0x0F;

    private static final int PKT_HELLO = 0x10;
    private static final int PKT_VIDEO_FRAME = 0x11;
    private static final int PKT_PONG = 0x12;
    private static final int PKT_ERROR = 0x13;
    private static final int PKT_DIRECT_READY = 0x14;
    private static final int PKT_APP_LIST = 0x15;
    private static final int CMD_RESIZE_VIRTUAL = 0x16;
    private static final int CMD_SET_AUDIO = 0x17;

    private static final Object WRITE_LOCK = new Object();
    private static volatile boolean screenOffActive = false;
    private static volatile boolean streaming = false;
    private static volatile boolean virtualDisplayMode = false;
    private static volatile boolean audioEnabled = true;
    private static final AtomicBoolean flexResizeRequested = new AtomicBoolean(false);
    private static volatile int pendingFlexW = 0;
    private static volatile int pendingFlexH = 0;
    private static volatile int pendingFlexDpi = 300;
    private static volatile int pendingFlexFps = 0;
    private static volatile int activeDisplayId = Display.DEFAULT_DISPLAY;
    private static volatile String lastVirtualApp = "";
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
        final boolean probeOnly = args != null && args.length > 0 && "--probe".equals(args[0]);
        if (probeOnly) {
            DisplayBridge.DisplayMetricsInfo info = DisplayBridge.getDisplayInfo();
            int tokens = DisplayBridge.getPhysicalDisplayTokens().length;
            System.out.println("LR_PHONE_DAEMON_PROBE ok=1 w=" + info.width + " h=" + info.height
                    + " rot=" + info.rotation + " dpi=" + info.densityDpi + " powerTokens=" + tokens);
            System.exit(0);
            return;
        }

        DisplayBridge.warmup();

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
        DirectTransport.ensureBackgroundExemptions();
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

        // 3s loopback keepalive prevents ColorOS OplusHansManager (5s freezer) & HyperOS Millet from
        // freezing PhoneHostService while LanRemote is minimized in background!
        final AtomicBoolean connAlive = new AtomicBoolean(true);
        Thread bgKeepalive = new Thread(() -> {
            byte[] hb = new byte[1];
            while (connAlive.get() && !socket.isClosed()) {
                try {
                    Thread.sleep(3000);
                    if (!connAlive.get() || socket.isClosed()) break;
                    hb[0] = (byte) (screenOffActive ? 1 : 0);
                    sendPacket(out, PKT_PONG, hb);
                } catch (Throwable ignored) {
                    break;
                }
            }
        }, "LanRemoteAppBgKeepalive");
        bgKeepalive.setDaemon(true);
        bgKeepalive.start();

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
            connAlive.set(false);
            bgKeepalive.interrupt();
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
                startStream(false, 0, 0, 0, maxDim, fps, bitrateKbps, preferHevc, startScreenOff, out);
                break;
            }
            case CMD_START_VIRTUAL: {
                if (body.length < 11) {
                    return;
                }
                int vw = ((body[0] & 0xFF) << 8) | (body[1] & 0xFF);
                int vh = ((body[2] & 0xFF) << 8) | (body[3] & 0xFF);
                int vdpi = ((body[4] & 0xFF) << 8) | (body[5] & 0xFF);
                int vfps = Math.max(30, Math.min(144, body[6] & 0xFF));
                int vkbps = ((body[7] & 0xFF) << 16) | ((body[8] & 0xFF) << 8) | (body[9] & 0xFF);
                boolean preferHevc = (body[10] & 0xFF) != 0;
                if (vw < 320 || vh < 320) {
                    // Width/Height == 0 -> switch back to Mirror Display 0 cleanly!
                    startStream(false, 0, 0, 0, 0, vfps, vkbps, preferHevc, false, out);
                } else if (virtualDisplayMode && streaming) {
                    // Already in VirtualDisplay -> trigger zero-restart flex-display in-place resize / FPS update!
                    pendingFlexW = vw;
                    pendingFlexH = vh;
                    pendingFlexDpi = vdpi;
                    pendingFlexFps = vfps;
                    flexResizeRequested.set(true);
                } else {
                    startStream(true, vw, vh, vdpi, 0, vfps, vkbps, preferHevc, false, out);
                }
                break;
            }
            case CMD_RESIZE_VIRTUAL: {
                if (body.length < 6 || !virtualDisplayMode || !streaming) {
                    return;
                }
                int rw = ((body[0] & 0xFF) << 8) | (body[1] & 0xFF);
                int rh = ((body[2] & 0xFF) << 8) | (body[3] & 0xFF);
                int rdpi = ((body[4] & 0xFF) << 8) | (body[5] & 0xFF);
                if (rw >= 320 && rh >= 320) {
                    pendingFlexW = rw;
                    pendingFlexH = rh;
                    pendingFlexDpi = rdpi;
                    pendingFlexFps = 0;
                    flexResizeRequested.set(true);
                }
                break;
            }
            case CMD_SET_AUDIO: {
                boolean enable = body.length > 0 && body[0] != 0;
                audioEnabled = enable;
                if (enable && DirectTransport.isConnected()) {
                    AudioBridge.start();
                } else {
                    AudioBridge.stop();
                }
                break;
            }
            case CMD_LIST_APPS: {
                sendAppListAsync(out);
                break;
            }
            case CMD_LAUNCH_APP: {
                final String target = new String(body, StandardCharsets.UTF_8).trim();
                final int targetDisplay = activeDisplayId;
                Thread launcher = new Thread(() -> {
                    if (VirtualDisplayBridge.launchAppOnDisplay(targetDisplay, target) && targetDisplay != Display.DEFAULT_DISPLAY) {
                        if (!"__CURRENT__".equals(target) && !target.isEmpty()) {
                            lastVirtualApp = target;
                        }
                    }
                }, "LanRemoteAppLauncher");
                launcher.setDaemon(true);
                launcher.start();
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
                System.out.println("LanRemote PhoneDaemon setScreenPowerMode(on=" + on + ") changed=" + changed);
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
                int targetDid = activeDisplayId;
                DisplayBridge.injectTouch(action, pointerId, x, y, touchDownTime, targetDid);
                // Only nudge PowerManager while mirroring physical screen ON so ACTION_DOWN has 0ms extra IPC latency
                if (!virtualDisplayMode && !screenOffActive && action == MotionEvent.ACTION_DOWN) {
                    DisplayBridge.pokeUserActivity(false);
                }
                break;
            }
            case CMD_KEY: {
                if (body.length < 4) {
                    return;
                }
                int keyCode = ((body[0] & 0xFF) << 8) | (body[1] & 0xFF);
                int action = body[2] & 0xFF;
                int meta = body[3] & 0xFF;
                int targetDid = activeDisplayId;
                if (action == 2) {
                    DisplayBridge.injectKey(keyCode, KeyEvent.ACTION_DOWN, meta, targetDid);
                    DisplayBridge.injectKey(keyCode, KeyEvent.ACTION_UP, meta, targetDid);
                } else {
                    DisplayBridge.injectKey(keyCode, action, meta, targetDid);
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
                DisplayBridge.injectScroll(x, y, deltaY / 120.0f, activeDisplayId);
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
                int targetDid = activeDisplayId;
                DisplayBridge.injectKey(KeyEvent.KEYCODE_V, KeyEvent.ACTION_DOWN, KeyEvent.META_CTRL_ON, targetDid);
                DisplayBridge.injectKey(KeyEvent.KEYCODE_V, KeyEvent.ACTION_UP, KeyEvent.META_CTRL_ON, targetDid);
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

    private static void sendAppListAsync(final DataOutputStream out) {
        Thread t = new Thread(() -> {
            try {
                byte[] bytes = VirtualDisplayBridge.listLaunchableAppsPayload().getBytes(StandardCharsets.UTF_8);
                sendOutbound(out, PKT_APP_LIST, bytes, bytes.length);
            } catch (Throwable ignored) {
            }
        }, "LanRemoteAppList");
        t.setDaemon(true);
        t.start();
    }

    private static synchronized void startStream(
            boolean isVirtual, int reqW, int reqH, int reqDpi,
            int maxDim, int fps, int bitrateKbps, boolean preferHevc, boolean startScreenOff,
            DataOutputStream out) {
        stopStreamOnly();
        streaming = true;
        Thread worker = new Thread(
                () -> runEncoderLoop(isVirtual, reqW, reqH, reqDpi, maxDim, fps, bitrateKbps, preferHevc, startScreenOff, out),
                isVirtual ? "LanRemoteVirtEncoder" : "LanRemotePhoneEncoder");
        encoderThread = worker;
        worker.start();
    }

    private static void runEncoderLoop(
            boolean isVirtual, int reqW, int reqH, int reqDpi,
            int maxDim, int fps, int bitrateKbps, boolean preferHevc, boolean startScreenOff,
            DataOutputStream out) {
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY); } catch (Throwable ignored) {}
        boolean firstStart = true;
        int curReqW = reqW;
        int curReqH = reqH;
        int curReqDpi = reqDpi;
        int curFps = fps;
        flexResizeRequested.set(false);
        DisplayBridge.CaptureDisplay persistedVirt = null;
        if (audioEnabled && DirectTransport.isConnected()) {
            AudioBridge.start();
        }
        try {
        while (streaming) {
            if (isVirtual && flexResizeRequested.compareAndSet(true, false)) {
                if (pendingFlexW >= 320 && pendingFlexH >= 320) {
                    curReqW = pendingFlexW;
                    curReqH = pendingFlexH;
                    curReqDpi = pendingFlexDpi;
                }
                if (pendingFlexFps > 0) {
                    curFps = pendingFlexFps;
                }
            }
            DisplayBridge.DisplayMetricsInfo info = DisplayBridge.getDisplayInfo();
            int targetFps = curFps > 0 ? Math.min(curFps, Math.max(60, info.refreshRate)) : Math.max(60, Math.min(144, info.refreshRate));
            DirectTransport.boostPerformanceMode(targetFps);

            int encW;
            int encH;
            if (isVirtual) {
                encW = Math.max(320, Math.min(2880, curReqW) & ~7);
                encH = Math.max(320, Math.min(2880, curReqH) & ~7);
                activeDisplayW = encW;
                activeDisplayH = encH;
                activeRotation = 0;
            } else {
                activeDisplayW = info.width;
                activeDisplayH = info.height;
                activeRotation = info.rotation;
                encW = Math.max(320, info.width & ~7);
                encH = Math.max(320, info.height & ~7);
                if (maxDim >= 720) {
                    int longest = Math.max(info.width, info.height);
                    if (longest > maxDim) {
                        double scale = (double) maxDim / (double) longest;
                        encW = Math.max(320, ((int) Math.round(info.width * scale)) & ~7);
                        encH = Math.max(320, ((int) Math.round(info.height * scale)) & ~7);
                    }
                }
            }
            activeEncW = encW;
            activeEncH = encH;

            MediaCodec codec = null;
            DisplayBridge.CaptureDisplay capture = null;
            // MediaTek Dimensity VPU's H.264 encoder (c2.mtk.avc.encoder) has zero DPB reorder, zero Open-GOP CRA
            // artifacts, +17% higher screen-off FPS, and half the RTT vs c2.mtk.hevc.encoder!
            // Qualcomm (c2.qti.hevc.encoder) stays on HEVC (0.16ms decode, 137fps VPU, rock-solid true screen-off).
            String probeHevc = pickHardwareEncoderName(MediaFormat.MIMETYPE_VIDEO_HEVC);
            boolean useHevc = preferHevc && !(probeHevc != null && probeHevc.contains("mtk"));
            int codecId = useHevc ? 2 : 1;
            int bitrateBps = Math.max(4000, bitrateKbps) * 1000;
            try {
                String mime = useHevc ? MediaFormat.MIMETYPE_VIDEO_HEVC : MediaFormat.MIMETYPE_VIDEO_AVC;
                try {
                    codec = createEncoder(mime, encW, encH, targetFps, bitrateBps);
                } catch (Throwable primaryErr) {
                    if (useHevc) {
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
                // scrcpy v4/v5.1 order: bind/resize VirtualDisplay BEFORE codec.start()!
                boolean newlyCreatedVirt = false;
                if (isVirtual) {
                    if (persistedVirt != null) {
                        boolean inPlaceOk = VirtualDisplayBridge.resizeDisplayInPlace(
                                persistedVirt, encW, encH, curReqDpi, inputSurface);
                        if (inPlaceOk) {
                            capture = persistedVirt;
                        } else {
                            persistedVirt.close();
                            persistedVirt = null;
                            capture = VirtualDisplayBridge.createIndependentDisplay(encW, encH, curReqDpi, targetFps, inputSurface);
                            persistedVirt = capture;
                            newlyCreatedVirt = true;
                        }
                    } else {
                        capture = VirtualDisplayBridge.createIndependentDisplay(encW, encH, curReqDpi, targetFps, inputSurface);
                        persistedVirt = capture;
                        newlyCreatedVirt = true;
                    }
                    activeDisplayId = capture.displayId;
                    virtualDisplayMode = true;
                } else {
                    capture = DisplayBridge.createCaptureDisplay(info.width, info.height, encW, encH, info.densityDpi, inputSurface);
                    activeDisplayId = Display.DEFAULT_DISPLAY;
                    virtualDisplayMode = false;
                }
                activeCapture = capture;
                codec.start();
                activeCodec = codec;

                if (isVirtual && newlyCreatedVirt) {
                    final int vdId = capture.displayId;
                    final String initialApp = lastVirtualApp.isEmpty() ? "__CURRENT__" : lastVirtualApp;
                    Thread bootApp = new Thread(() -> {
                        try { Thread.sleep(150); } catch (InterruptedException ignored) {}
                        if (!streaming || activeDisplayId != vdId) return;
                        VirtualDisplayBridge.launchAppOnDisplay(vdId, initialApp);
                    }, "LanRemoteVdInitApp");
                    bootApp.setDaemon(true);
                    bootApp.start();
                    sendAppListAsync(out);
                } else if (!isVirtual && firstStart && startScreenOff) {
                    firstStart = false;
                    if (DisplayBridge.setScreenPowerMode(false)) {
                        screenOffActive = true;
                    }
                }

                // Background orientation watcher (only for physical Display 0 mirroring)
                final AtomicBoolean orientationChanged = new AtomicBoolean(false);
                final int watchRot = activeRotation;
                final int watchW = activeDisplayW;
                final int watchH = activeDisplayH;
                Thread rotWatcher = null;
                if (!isVirtual) {
                    rotWatcher = new Thread(() -> {
                        while (streaming && !orientationChanged.get() && !flexResizeRequested.get()) {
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
                }

                MediaCodec.BufferInfo bi = new MediaCodec.BufferInfo();
                byte[] reusableFrame = new byte[256 * 1024];
                boolean waitingForIdr = false;
                while (streaming && !orientationChanged.get() && !flexResizeRequested.get()) {
                    int idx = codec.dequeueOutputBuffer(bi, 8000);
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
                                int flags = 0;
                                if (isConfig) flags |= 1;
                                if (isKey) flags |= 2;
                                if (codecId == 2) flags |= 4;
                                if (screenOffActive) flags |= 8;
                                if (isVirtual) flags |= 16;
                                if (DirectTransport.isConnected()) {
                                    // Direct zero-copy enqueue into async TX thread so MediaCodec buffer releases in <0.05ms!
                                    boolean needIdr = DirectTransport.enqueueVideoFrame(
                                            flags, encW, encH, activeRotation, bi.presentationTimeUs,
                                            buf, bi.offset, bi.size, isConfig, isKey);
                                    if (needIdr && !isConfig) {
                                        waitingForIdr = true;
                                        requestKeyframe();
                                    }
                                } else if (out != null) {
                                    int totalLen = 14 + bi.size;
                                    if (reusableFrame.length < totalLen) {
                                        reusableFrame = new byte[Math.max(totalLen, reusableFrame.length * 2)];
                                    }
                                    buf.position(bi.offset);
                                    buf.limit(bi.offset + bi.size);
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
                                        waitingForIdr = true;
                                        requestKeyframe();
                                    }
                                }
                            }
                        } finally {
                            codec.releaseOutputBuffer(idx, false);
                        }
                    }
                }
                if (rotWatcher != null) {
                    rotWatcher.interrupt();
                }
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
                boolean keepVirtForFlex = isVirtual && streaming && flexResizeRequested.get() && persistedVirt != null;
                if (!keepVirtForFlex) {
                    if (isVirtual) {
                        activeDisplayId = Display.DEFAULT_DISPLAY;
                        virtualDisplayMode = false;
                    }
                    if (capture != null) {
                        capture.close();
                        if (capture == persistedVirt) {
                            persistedVirt = null;
                        }
                    }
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
        } finally {
            if (persistedVirt != null) {
                persistedVirt.close();
                persistedVirt = null;
            }
            if (isVirtual) {
                activeDisplayId = Display.DEFAULT_DISPLAY;
                virtualDisplayMode = false;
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

    private static MediaCodec createEncoder(String mime, int w, int h, int fps, int bitrateBps) throws IOException {
        String hwName = pickHardwareEncoderName(mime);
        boolean isMtk = hwName != null && hwName.contains("mtk");
        boolean isQti = hwName != null && hwName.contains("qti");
        // Hardware-matrix proven per-SoC profiles (scrcpy v3.x foundation + real-silicon tuning):
        //  - Qualcomm Snapdragon (c2.qti.hevc.encoder):
        //      CBR + KEY_OPERATING_RATE=144 + KEY_LATENCY=0 + qti-ext-enc-low-latency=1 + 36Mbps
        //      -> jumps real bitrate 4x (7Mbps -> 29-36Mbps) AND cuts worst-case encode latency 4.9x (434ms -> 88ms)!
        //      -> at 2160x1352 high-FPS mode hits 118.5fps / gap p50=5.3ms / enc max=67ms!
        //  - MediaTek Dimensity (c2.mtk.avc.encoder):
        //      Clean scrcpy v3.x VBR (NO operating-rate / NO CBR / NO vendor keys which throttle MTK to 54fps!)
        //      KEY_FRAME_RATE=60, KEY_LATENCY=1, 24-28Mbps -> 115-116fps bright / 60fps screen-off & crisp text!
        int targetBitrate = isQti
                ? Math.max(16_000_000, Math.min(bitrateBps, 60_000_000))
                : Math.max(12_000_000, Math.min(bitrateBps, 28_000_000));
        MediaFormat fmt = MediaFormat.createVideoFormat(mime, w, h);
        fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        fmt.setInteger(MediaFormat.KEY_BIT_RATE, targetBitrate);
        fmt.setInteger(MediaFormat.KEY_FRAME_RATE, isQti ? Math.max(60, fps) : 60);
        fmt.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED);
        fmt.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 10);
        fmt.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 100_000L);
        try {
            fmt.setInteger(MediaFormat.KEY_PRIORITY, 0);
            fmt.setInteger(MediaFormat.KEY_LATENCY, isMtk ? 1 : 0);
            fmt.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
            fmt.setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1);
            if (isQti) {
                fmt.setInteger(MediaFormat.KEY_OPERATING_RATE, Math.max(120, fps));
                fmt.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR);
                fmt.setInteger("vendor.qti-ext-enc-low-latency.enable", 1);
            }
            if (fps > 0 && fps < 120) {
                fmt.setFloat(MediaFormat.KEY_MAX_FPS_TO_ENCODER, (float) fps);
            }
        } catch (Throwable ignored) {
        }
        MediaCodec codec = hwName != null ? MediaCodec.createByCodecName(hwName) : MediaCodec.createEncoderByType(mime);
        try {
            codec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        } catch (Throwable strictErr) {
            MediaFormat clean = MediaFormat.createVideoFormat(mime, w, h);
            clean.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
            clean.setInteger(MediaFormat.KEY_BIT_RATE, targetBitrate);
            clean.setInteger(MediaFormat.KEY_FRAME_RATE, 60);
            clean.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 10);
            clean.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 100_000L);
            try {
                clean.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
                clean.setInteger(MediaFormat.KEY_PRIORITY, 0);
                clean.setInteger(MediaFormat.KEY_LATENCY, 1);
            } catch (Throwable ignored) {
            }
            codec.configure(clean, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        }
        System.out.println("LanRemote PhoneDaemon encoder=" + codec.getName()
                + " hw=" + codec.getCodecInfo().isHardwareAccelerated()
                + " " + w + "x" + h + (isQti ? " cbr=" : " vbr=") + (targetBitrate / 1000)
                + "kbps targetMaxHz=" + fps);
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
        virtualDisplayMode = false;
        activeDisplayId = Display.DEFAULT_DISPLAY;
    }

    private static synchronized void stopStreamAndRestorePower() {
        AudioBridge.stop();
        audioEnabled = true;
        stopStreamOnly();
        if (screenOffActive) {
            DisplayBridge.setScreenPowerMode(true);
            screenOffActive = false;
        }
        DirectTransport.restorePerformanceMode();
    }

    private static long sendOutbound(DataOutputStream fallbackOut, int type, byte[] payload, int length) throws IOException {
        if (DirectTransport.isConnected()) {
            // Non-blocking priority control reply so LanRemoteDirectRx (touch/click/power) NEVER stalls on video TX!
            DirectTransport.enqueueControlReply(type, payload, length);
            return 0L;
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
