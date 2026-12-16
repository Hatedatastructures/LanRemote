package org.lanremote.phonehost.daemon;

import java.util.Random;

/** 7f693b6. Changing the phone's DPI must never change the mirrored display identity. */
public final class DisplayProperties {
    public static void main(String[] args) throws Exception {
        Random random = new Random(0x4c523532L);
        for (int i = 0; i < 128; ++i) {
            int w = 2 * (160 + random.nextInt(1600));
            int h = 2 * (160 + random.nextInt(1600));
            int dpi = 120 + random.nextInt(800);
            var capture = DisplayBridge.createCaptureDisplay(1440, 3088, w, h, dpi, null);
            var display = capture.virtualDisplay;
            try (capture) {
                if (display.width != w || display.height != h || display.source != 0 || capture.displayId != 0)
                    throw new AssertionError("Unexpected mirror parameters at dpi " + dpi);
            }
            if (display.releases != 1) throw new AssertionError("unbalanced release");
        }
        System.out.println("128 synthetic display configurations passed");
    }
}
