package org.lanremote.phonehost.daemon;

import java.util.Arrays;

/** Aggregated intervals for the direct video writer. No frame contents or device identifiers. */
final class FrameTimings {
    private static final int SAMPLES = 240;
    private final long[] encode = new long[SAMPLES];
    private final long[] queue = new long[SAMPLES];
    private final long[] send = new long[SAMPLES];
    private int count;

    void record(long ptsUs, long encodedUs, long startUs, long sentUs) {
        if (ptsUs <= 0 || encodedUs < ptsUs || encodedUs - ptsUs > 2_000_000L) return;
        encode[count] = encodedUs - ptsUs;
        queue[count] = startUs - encodedUs;
        send[count] = sentUs - startUs;
        if (++count == SAMPLES) {
            System.out.println("VideoP95Us frames=" + count + " sourceToCodec=" + p95(encode)
                    + " queued=" + p95(queue) + " encryptWrite=" + p95(send)
                    + " maxSource=" + encode[SAMPLES - 1] + " maxQueue=" + queue[SAMPLES - 1]
                    + " maxWrite=" + send[SAMPLES - 1]);
            count = 0;
        }
    }

    private static long p95(long[] values) {
        Arrays.sort(values);
        return values[SAMPLES * 95 / 100 - 1];
    }
}
