package org.lanremote.phonehost.daemon;

/** Adjust only the encoder bit rate. Ignore isolated sync frames and recover conservatively. */
final class VideoBudget {
    private final int ceiling;
    private final int floor;
    private int target;
    private int samples;
    private int blocked;
    private long bits;
    private long since;
    private int quiet;
    private boolean previousOverrun;
    private long holdUntilUs;

    static int initialRate(boolean qti, int width, int height, int fps, int requested) {
        if (qti && fps >= 120 && requested == 36_000_000 && (long) width * height > 4_000_000) {
            return 48_000_000;
        }
        return qti ? Math.max(16_000_000, Math.min(requested, 60_000_000))
                   : Math.max(12_000_000, Math.min(requested, 28_000_000));
    }

    // These adjustments apply only to the tested high-refresh mirror profiles.
    static int mirrorRate(int base, boolean fastAvc, boolean fastHevc, boolean limited) {
        if (fastAvc) return Math.min(base, 15_000_000);
        if (fastHevc && base == 36_000_000) return limited ? 38_000_000 : 40_000_000;
        return base;
    }

    static int panelRate(int fullRate, boolean off) {
        // Keep more bits per frame than at 120/144 Hz, but reduce the size of individual Wi-Fi bursts.
        return off ? Math.min(fullRate, Math.max(18_000_000, fullRate / 3 * 2)) : fullRate;
    }

    VideoBudget(int initial) {
        ceiling = initial;
        floor = Math.min(initial, Math.max(12_000_000, initial / 2));
        target = initial;
    }

    int observe(long nowUs, int size, boolean congested) {
        return observe(nowUs, size, congested, false);
    }

    int observe(long nowUs, int size, boolean congested, boolean stall) {
        if (stall && nowUs >= holdUntilUs) {
            // Reduce the next burst immediately. Count a blocked write and its queue only once.
            int previous = target;
            target = Math.max(floor, target * 4 / 5);
            holdUntilUs = nowUs + 750_000L;
            since = nowUs;
            samples = blocked = quiet = 0;
            bits = 0;
            previousOverrun = false;
            return previous == target ? 0 : target;
        }
        if (nowUs < holdUntilUs) return 0;
        if (since == 0) since = nowUs;
        ++samples;
        bits += size * 8L;
        if (congested) ++blocked;
        long elapsed = nowUs - since;
        if (elapsed < 500_000L) return 0;
        int previous = target;
        boolean overrun = samples >= 12 && bits * 1_000_000L > (long) ceiling * elapsed * 3 / 2;
        if (samples >= 12 && (blocked >= 4 || (overrun && previousOverrun))) {
            target = Math.max(floor, target * 4 / 5);
            quiet = 0;
        } else if (blocked == 0 && samples >= 12) {
            if (++quiet >= 5) {
                target = Math.min(ceiling, target + 2_000_000);
                quiet = 0;
            }
        } else {
            quiet = 0;
        }
        previousOverrun = overrun && previous == target;
        since = nowUs;
        samples = 0;
        blocked = 0;
        bits = 0;
        return previous == target ? 0 : target;
    }
}
