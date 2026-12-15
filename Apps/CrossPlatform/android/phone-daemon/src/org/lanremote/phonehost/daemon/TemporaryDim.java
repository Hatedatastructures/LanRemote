package org.lanremote.phonehost.daemon;

import android.os.Build;
import android.os.SystemClock;
import android.view.Display;

import java.lang.reflect.Method;

/** Session-only brightness preview. All changes, including delayed wakes, use the same lock. */
final class TemporaryDim {
    private static volatile boolean active;
    private static volatile boolean supported = true;
    private static double previous = -1;
    private static long generation;

    static boolean active() {
        return active;
    }

    static boolean supported() {
        return supported;
    }

    private static Object manager() throws ReflectiveOperationException {
        return Class.forName("android.hardware.display.DisplayManagerGlobal").getMethod("getInstance").invoke(null);
    }

    private static void apply(Object manager, float value) throws ReflectiveOperationException {
        Method method = manager.getClass().getMethod("setTemporaryBrightness", int.class, float.class);
        method.invoke(manager, Display.DEFAULT_DISPLAY, value);
    }

    // The PHP110 uses raw brightness units. Both NaN and -1 clamp to 4 on this firmware.
    // Re-applying the user's current level clears its override without opening BrightnessDialog.
    private static boolean rawPanel() {
        return "PHP110".equalsIgnoreCase(Build.MODEL);
    }

    private static float currentLevel(Object manager) throws ReflectiveOperationException {
        return (Float) manager.getClass().getMethod("getBrightness", int.class)
                .invoke(manager, Display.DEFAULT_DISPLAY);
    }

    static float restoreLevel(boolean raw, float level) {
        return raw && Float.isFinite(level) && level > 1 ? level : Float.NaN;
    }

    static synchronized boolean set(boolean enable) {
        if (active == enable) return true;
        ++generation;
        try {
            Object manager = manager();
            boolean raw = rawPanel();
            if (enable) {
                previous = raw ? currentLevel(manager) : DisplayBridge.readCurrentBrightnessRaw();
                if (raw && !Float.isFinite(restoreLevel(true, (float) previous))) return false;
                apply(manager, 0f);
            } else {
                float restore = raw ? restoreLevel(true, currentLevel(manager)) : Float.NaN;
                if (raw && !Float.isFinite(restore)) restore = (float) previous;
                apply(manager, restore);
                if (!raw) DisplayBridge.restoreVendorBrightness(previous);
            }
            active = enable;
            return true;
        } catch (ReflectiveOperationException | RuntimeException failed) {
            supported = false;
            System.err.println("Temporary brightness unavailable: " + failed.getClass().getSimpleName());
            return false;
        }
    }

    static synchronized void onPanelPower(boolean on) {
        long request = ++generation;
        if (!on || active || !rawPanel()) return;
        Thread thread = new Thread(() -> {
            SystemClock.sleep(90);
            refreshBacklight(request);
        }, "LanRemotePanelWake");
        thread.setDaemon(true);
        thread.start();
    }

    private static synchronized void refreshBacklight(long request) {
        if (request != generation || active) return;
        // SurfaceControl can report ON while the OLED remains dark. Pulse only the preview,
        // never the persistent brightness. Hold the lock so a newer dim cannot be overwritten.
        try {
            Object manager = manager();
            float level = restoreLevel(true, currentLevel(manager));
            if (!Float.isFinite(level)) return;
            try {
                apply(manager, level > 16f ? Math.round(level * 0.94f) : level + 2f);
                SystemClock.sleep(120);
            } finally {
                float latest = restoreLevel(true, (float) DisplayBridge.readCurrentBrightnessRaw());
                apply(manager, Float.isFinite(latest) ? latest : level);
            }
            System.out.println("Mirror backlight refreshed");
        } catch (ReflectiveOperationException | RuntimeException failed) {
            System.err.println("Mirror backlight refresh failed: " + failed.getClass().getSimpleName());
            DisplayBridge.restoreVendorBrightness(DisplayBridge.readCurrentBrightnessRaw());
        }
    }

    private TemporaryDim() {}
}
