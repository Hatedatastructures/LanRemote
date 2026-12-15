package org.lanremote.phonehost.daemon;

import android.media.MediaCodec;
import android.media.MediaFormat;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLExt;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.view.Surface;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Locale;
import java.util.concurrent.locks.LockSupport;
import java.util.concurrent.atomic.AtomicReference;

/** Synthetic scrolling cards rendered into the production codec. No display capture or input events. */
public final class PhoneEncoderProbe {
    private static final long SECOND = 1_000_000_000L;

    private static void require(boolean ok) {
        if (!ok) throw new IllegalStateException("EGL error " + EGL14.eglGetError());
    }

    private static void draw(int w, int h, int frame) {
        GLES20.glDisable(GLES20.GL_SCISSOR_TEST);
        GLES20.glClearColor(.91f, .92f, .97f, 1f);
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        GLES20.glEnable(GLES20.GL_SCISSOR_TEST);
        int step = h / 8;
        for (int i = 0; i < 10; ++i) {
            int y = (i * step + frame * h / 180) % (10 * step) - step;
            GLES20.glScissor(w / 24, y, w * 11 / 12, step * 9 / 10);
            GLES20.glClearColor(.16f + .06f * i, .3f, .65f, 1f);
            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
            GLES20.glClearColor(.95f, .95f, .95f, 1f);
            for (int row = 1; row <= 4; ++row) {
                GLES20.glScissor(w / 6, y + row * step / 6, w / (row + 1), step / 20);
                GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
            }
        }
    }

    private static void measure(MediaCodec codec, EGLDisplay display, EGLSurface window,
            int w, int h, int hz) throws Exception {
        ArrayList<Long> times = new ArrayList<>();
        int sent = 0;
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        long start = System.nanoTime();
        long next = start;
        long stop = start + 3 * SECOND;
        AtomicReference<Exception> error = new AtomicReference<>();
        Thread drain = new Thread(() -> {
            try {
                while (System.nanoTime() < stop + 3 * SECOND) {
                    int idx = codec.dequeueOutputBuffer(info, 8000);
                    if (idx < 0) continue;
                    long received = System.nanoTime();
                    long pts = info.presentationTimeUs * 1000L;
                    if (info.size > 0 && (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0
                            && pts >= start + SECOND / 2 && pts < stop) {
                        times.add(received - pts);
                    }
                    codec.releaseOutputBuffer(idx, false);
                    if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) return;
                }
                throw new IllegalStateException("drain timeout");
            } catch (Exception e) {
                error.set(e);
            }
        });
        drain.start();
        while (System.nanoTime() < stop && error.get() == null) {
            long now = System.nanoTime();
            if (now >= next) {
                int tick = (int) ((now - start) * hz / SECOND);
                next = start + ((tick + 1L) * SECOND + hz - 1) / hz;
                draw(w, h, tick);
                require(EGLExt.eglPresentationTimeANDROID(display, window, System.nanoTime()));
                require(EGL14.eglSwapBuffers(display, window));
                ++sent;
            } else {
                LockSupport.parkNanos(Math.min(500000L, next - now));
            }
        }
        codec.signalEndOfInputStream();
        drain.join();
        if (error.get() != null) throw error.get();
        int frames = times.size();
        if (frames < 20) throw new IllegalStateException("insufficient samples " + frames);
        Collections.sort(times);
        System.out.printf(Locale.ROOT,
                "PROBE %dx%d target=%d sent=%d samples=%d fps=%.1f p50=%.2f p95=%.2f max=%.2f ms%n",
                w, h, hz, sent, frames, frames / 2.5, times.get(frames / 2) / 1e6,
                times.get((int) Math.ceil(frames * .95) - 1) / 1e6, times.get(frames - 1) / 1e6);
    }

    private static void run(Method factory, String mime, int w, int h, int hz, int bitrate, int inputHz) throws Exception {
        MediaCodec codec = (MediaCodec) factory.invoke(null, mime, w, h, hz, bitrate);
        Surface input = codec.createInputSurface();
        EGLDisplay display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        EGLContext context = EGL14.EGL_NO_CONTEXT;
        EGLSurface window = EGL14.EGL_NO_SURFACE;
        try {
            require(EGL14.eglInitialize(display, new int[2], 0, new int[2], 0));
            int[] config = { EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                    EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                    EGL14.EGL_SURFACE_TYPE, EGL14.EGL_WINDOW_BIT, 0x3142, 1, EGL14.EGL_NONE };
            EGLConfig[] configs = new EGLConfig[1];
            require(EGL14.eglChooseConfig(display, config, 0, configs, 0, 1, new int[1], 0));
            context = EGL14.eglCreateContext(display, configs[0], EGL14.EGL_NO_CONTEXT,
                    new int[]{ EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE }, 0);
            window = EGL14.eglCreateWindowSurface(display, configs[0], input, new int[]{ EGL14.EGL_NONE }, 0);
            require(EGL14.eglMakeCurrent(display, window, window, context));
            codec.start();
            measure(codec, display, window, w, h, inputHz);
        } finally {
            EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
            if (window != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, window);
            if (context != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(display, context);
            EGL14.eglTerminate(display);
            input.release();
            codec.release();
        }
    }

    private static int variant;

    // Compare encoder scheduling hints on the same surface without changing device settings.
    private static MediaCodec compareHints(String mime, int w, int h, int hz, int bitrate) throws Exception {
        MediaCodec codec = MediaCodec.createByCodecName("c2.mtk.avc.encoder");
        MediaFormat format = MediaFormat.createVideoFormat(mime, w, h);
        format.setInteger(MediaFormat.KEY_COLOR_FORMAT,
                android.media.MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        format.setInteger(MediaFormat.KEY_BIT_RATE, bitrate);
        format.setInteger(MediaFormat.KEY_FRAME_RATE, (variant & 1) != 0 ? hz : 60);
        format.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED);
        format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 10);
        format.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 100_000L);
        format.setInteger(MediaFormat.KEY_PRIORITY, 0);
        format.setInteger(MediaFormat.KEY_LATENCY, (variant & 4) != 0 ? 0 : 1);
        format.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
        format.setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1);
        if ((variant & 2) != 0) format.setInteger(MediaFormat.KEY_OPERATING_RATE, hz);
        System.out.println("variant=" + variant + " hz=" + hz);
        codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        return codec;
    }

    public static void main(String[] args) throws Exception {
        Method factory = PhoneDaemonMain.class.getDeclaredMethod("createEncoder",
                String.class, int.class, int.class, int.class, int.class);
        factory.setAccessible(true);
        boolean pad = "pad".equals(args[0]);
        int width = pad ? 2880 : 1240;
        int height = pad ? 1800 : 2772;
        if ("rates".equals(args[0])) {
            Method hints = PhoneEncoderProbe.class.getDeclaredMethod("compareHints",
                    String.class, int.class, int.class, int.class, int.class);
            variant = 1;
            for (int hz : new int[]{120, 144, 180, 240}) {
                run(hints, MediaFormat.MIMETYPE_VIDEO_AVC, 856, 1920, hz, 28000000, 120);
                run(hints, MediaFormat.MIMETYPE_VIDEO_AVC, 1240, 2768, hz, 28000000, 120);
            }
            return;
        }
        if ("hints".equals(args[0])) {
            Method hints = PhoneEncoderProbe.class.getDeclaredMethod("compareHints",
                    String.class, int.class, int.class, int.class, int.class);
            for (variant = 0; variant < 8; ++variant) {
                run(hints, MediaFormat.MIMETYPE_VIDEO_AVC, 856, 1920, 120, 28000000, 120);
            }
            return;
        }
        if ("caps".equals(args[0])) {
            for (int cap : new int[]{60, 72, 80, 90, 120, 60}) {
                run(factory, MediaFormat.MIMETYPE_VIDEO_AVC, 856, 1920, cap, 28000000, 120);
            }
            return;
        }
        for (int limit : new int[]{0, 2160, 1920, 1920, 2160, 0}) {
            double scale = limit == 0 ? 1.0 : (double) limit / Math.max(width, height);
            int w = (int) Math.round(width * scale) & ~7;
            int h = (int) Math.round(height * scale) & ~7;
            run(factory, pad ? MediaFormat.MIMETYPE_VIDEO_HEVC : MediaFormat.MIMETYPE_VIDEO_AVC,
                    w, h, args.length > 1 ? Integer.parseInt(args[1]) : (pad ? 144 : 120),
                    limit == 1920 ? 28000000 : 36000000, pad ? 144 : 120);
        }
    }
}
