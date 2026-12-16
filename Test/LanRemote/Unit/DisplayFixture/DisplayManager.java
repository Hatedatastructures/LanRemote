package android.hardware.display;

import android.view.Surface;

/** JVM test double for the static Android 14 display mirror API. */
public final class DisplayManager {
    public static VirtualDisplay createVirtualDisplay(String name, int width, int height, int display, Surface surface) {
        return new VirtualDisplay(width, height, display);
    }
}
