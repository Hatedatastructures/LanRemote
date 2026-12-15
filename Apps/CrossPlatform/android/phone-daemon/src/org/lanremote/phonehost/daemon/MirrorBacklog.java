package org.lanremote.phonehost.daemon;

/** Per-encoder overload detection for display-mirror timestamps in Android's monotonic time base. */
final class MirrorBacklog {
    /** Limit pixels before sacrificing refresh. A new manual selection starts with its requested size. */
    static int nextLimit(int width, int height) {
        int edge = Math.max(width, height);
        if (edge > 2304) return 2304;
        if (edge > 1920) return 1920;
        return 0;
    }

    private int busySamples;
    private int windowSamples;
    private long windowStart;
    private long lastPts;

    // A 144 Hz compositor can fall behind in floating-window mode, even at 1920 pixels.
    // Reject isolated spikes, repeated idle frames and slow-start transients.
    boolean shouldLimitInput(long nowUs, long ptsUs) {
        long age = nowUs - ptsUs;
        if (ptsUs <= 0 || ptsUs <= lastPts || ptsUs - lastPts > 100_000L || age < 0 || age > 950_000L) {
            windowStart = 0;
        }
        lastPts = ptsUs;
        if (windowStart == 0) {
            windowStart = nowUs;
            windowSamples = busySamples = 0;
            return false;
        }
        ++windowSamples;
        if (age >= 60_000L) ++busySamples;
        if (nowUs - windowStart < 500_000L) return false;
        boolean busy = windowSamples >= 30 && busySamples * 5 >= windowSamples * 3;
        windowStart = nowUs;
        windowSamples = busySamples = 0;
        return busy;
    }

    private long startUs;
    private long previousUs;
    private long slowSinceUs;
    private int slowFrames;

    boolean overloaded(long nowUs, long ptsUs) {
        long ageUs = nowUs - ptsUs;
        if (startUs == 0 || ptsUs <= previousUs || nowUs - previousUs > 1_000_000L) {
            startUs = nowUs;
            slowFrames = 0;
        }
        previousUs = ptsUs;
        if (ptsUs <= 0 || ageUs < 85_000L || ageUs > 950_000L || nowUs - startUs < 700_000L) {
            slowFrames = 0;
            return false;
        }
        if (slowFrames++ == 0) slowSinceUs = nowUs;
        return slowFrames >= 10 && nowUs - slowSinceUs >= 250_000L;
    }
}
