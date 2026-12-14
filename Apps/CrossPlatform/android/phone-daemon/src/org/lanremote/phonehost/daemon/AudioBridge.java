package org.lanremote.phonehost.daemon;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.os.Process;

import java.lang.reflect.Method;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Low-latency system audio playback capture (scrcpy v5 AudioDirectCapture / REMOTE_SUBMIX).
 * Captures 48kHz stereo 16-bit PCM in 10ms (1920B) frames with zero codec latency and DTX silence
 * gating (0 Mbps when silent), and guarantees immediate release on mute/disconnect so the phone's
 * speakers are NEVER left captured.
 */
final class AudioBridge {
    static final int SAMPLE_RATE = 48000;
    static final int CHANNELS = 2;
    private static final int FRAME_BYTES = (SAMPLE_RATE / 100) * CHANNELS * 2; // 10ms = 1920 bytes
    private static final int SILENCE_HOLD_FRAMES = 30; // 300ms tail before DTX silence gate

    private static final AtomicBoolean running = new AtomicBoolean(false);
    private static volatile Thread captureThread;
    private static volatile AudioRecord activeRecord;

    static synchronized void start() {
        if (running.get()) {
            return;
        }
        running.set(true);
        Thread worker = new Thread(AudioBridge::runCaptureLoop, "LanRemoteAudioCap");
        worker.setDaemon(true);
        worker.setPriority(Thread.MAX_PRIORITY);
        captureThread = worker;
        worker.start();
    }

    static synchronized void stop() {
        running.set(false);
        AudioRecord rec = activeRecord;
        activeRecord = null;
        if (rec != null) {
            try { rec.stop(); } catch (Throwable ignored) {}
            try { rec.release(); } catch (Throwable ignored) {}
        }
        Thread t = captureThread;
        captureThread = null;
        if (t != null && t != Thread.currentThread()) {
            t.interrupt();
            try { t.join(500); } catch (InterruptedException ignored) {}
        }
    }

    static boolean isRunning() {
        return running.get();
    }

    private static AudioRecord createRemoteSubmixRecord() throws Exception {
        Context shellCtx = VirtualDisplayBridge.getShellContext();
        AudioFormat af = new AudioFormat.Builder()
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(SAMPLE_RATE)
                .setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
                .build();
        AudioAttributes.Builder ab = new AudioAttributes.Builder();
        Method setPreset = AudioAttributes.Builder.class.getMethod("setInternalCapturePreset", int.class);
        setPreset.invoke(ab, MediaRecorder.AudioSource.REMOTE_SUBMIX);
        AudioAttributes aa = ab.build();

        int minBuf = AudioRecord.getMinBufferSize(
                SAMPLE_RATE, AudioFormat.CHANNEL_IN_STEREO, AudioFormat.ENCODING_PCM_16BIT);
        int bufSize = Math.max(minBuf * 2, FRAME_BYTES * 8);

        AudioRecord.Builder rb = new AudioRecord.Builder()
                .setAudioFormat(af)
                .setBufferSizeInBytes(bufSize);
        try {
            AudioRecord.Builder.class.getMethod("setContext", Context.class).invoke(rb, shellCtx);
        } catch (Throwable ignored) {
        }
        AudioRecord.Builder.class.getMethod("setAudioAttributes", AudioAttributes.class).invoke(rb, aa);
        return rb.build();
    }

    private static boolean hasSignal(byte[] pcm, int offset, int len) {
        int end = offset + len;
        for (int i = offset; i + 1 < end; i += 2) {
            int sample = (pcm[i] & 0xFF) | (pcm[i + 1] << 8);
            if (sample > 4 || sample < -4) {
                return true;
            }
        }
        return false;
    }

    private static void runCaptureLoop() {
        try {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO);
        } catch (Throwable ignored) {
        }
        AudioRecord rec = null;
        try {
            rec = createRemoteSubmixRecord();
            if (rec.getState() != AudioRecord.STATE_INITIALIZED) {
                throw new IllegalStateException("AudioRecord uninitialized");
            }
            activeRecord = rec;
            rec.startRecording();
            System.out.println("LanRemote AudioBridge ACTIVE (48kHz stereo PCM REMOTE_SUBMIX)");

            byte[] packet = new byte[3 + FRAME_BYTES];
            packet[0] = (byte) ((SAMPLE_RATE >> 8) & 0xFF);
            packet[1] = (byte) (SAMPLE_RATE & 0xFF);
            packet[2] = (byte) CHANNELS;
            int silentRun = SILENCE_HOLD_FRAMES;

            while (running.get() && DirectTransport.isConnected()) {
                int got = rec.read(packet, 3, FRAME_BYTES, AudioRecord.READ_BLOCKING);
                if (got <= 0) {
                    if (!running.get()) break;
                    try { Thread.sleep(5); } catch (InterruptedException ie) { break; }
                    continue;
                }
                if (hasSignal(packet, 3, got)) {
                    silentRun = 0;
                } else {
                    silentRun++;
                    if (silentRun > SILENCE_HOLD_FRAMES) {
                        continue; // DTX silence gate: 0 bytes sent while phone is silent
                    }
                }
                DirectTransport.enqueueAudioFrame(packet, 3 + got);
            }
        } catch (Throwable err) {
            if (running.get()) {
                System.err.println("LanRemote AudioBridge stopped: " + err);
            }
        } finally {
            running.set(false);
            if (rec != null) {
                try { rec.stop(); } catch (Throwable ignored) {}
                try { rec.release(); } catch (Throwable ignored) {}
            }
            if (activeRecord == rec) {
                activeRecord = null;
            }
            System.out.println("LanRemote AudioBridge RELEASED");
        }
    }
}
