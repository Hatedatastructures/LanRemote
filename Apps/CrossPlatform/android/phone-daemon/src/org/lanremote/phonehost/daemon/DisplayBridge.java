package org.lanremote.phonehost.daemon;

import android.content.ClipData;
import android.graphics.Rect;
import android.hardware.display.VirtualDisplay;
import android.os.Build;
import android.os.IBinder;
import android.os.IInterface;
import android.os.SystemClock;
import android.view.Display;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;

import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * Reflection bridge for Android 11-16 shell-privileged display capture,
 * physical screen power control (true screen-off), input injection, and clipboard.
 */
final class DisplayBridge {
    static final int POWER_MODE_OFF = 0;
    static final int POWER_MODE_NORMAL = 2;

    static final class DisplayMetricsInfo {
        final int width;
        final int height;
        final int rotation;
        final int densityDpi;
        final int refreshRate;

        DisplayMetricsInfo(int width, int height, int rotation, int densityDpi, int refreshRate) {
            this.width = width;
            this.height = height;
            this.rotation = rotation;
            this.densityDpi = densityDpi;
            this.refreshRate = refreshRate;
        }
    }

    static final class CaptureDisplay implements AutoCloseable {
        private final VirtualDisplay virtualDisplay;
        private final IBinder surfaceControlToken;
        final int displayId;

        CaptureDisplay(VirtualDisplay virtualDisplay, IBinder surfaceControlToken) {
            this(virtualDisplay, surfaceControlToken, Display.DEFAULT_DISPLAY);
        }

        CaptureDisplay(VirtualDisplay virtualDisplay, IBinder surfaceControlToken, int displayId) {
            this.virtualDisplay = virtualDisplay;
            this.surfaceControlToken = surfaceControlToken;
            this.displayId = displayId;
        }

        @Override
        public void close() {
            if (virtualDisplay != null) {
                try {
                    virtualDisplay.release();
                } catch (Throwable ignored) {
                }
            }
            if (surfaceControlToken != null) {
                try {
                    Class<?> sc = Class.forName("android.view.SurfaceControl");
                    Method destroy = sc.getMethod("destroyDisplay", IBinder.class);
                    destroy.invoke(null, surfaceControlToken);
                } catch (Throwable ignored) {
                }
            }
        }
    }

    private static Class<?> displayControlClass;
    private static boolean displayControlResolved;

    private static Class<?> resolveDisplayControlClass() {
        if (displayControlResolved) {
            return displayControlClass;
        }
        displayControlResolved = true;
        if (Build.VERSION.SDK_INT < 34) {
            return null;
        }
        try {
            Class<?> factory = Class.forName("com.android.internal.os.ClassLoaderFactory");
            Method create = factory.getDeclaredMethod(
                    "createClassLoader", String.class, String.class, String.class,
                    ClassLoader.class, int.class, boolean.class, String.class);
            ClassLoader loader = (ClassLoader) create.invoke(
                    null, "/system/framework/services.jar", null, null,
                    ClassLoader.getSystemClassLoader(), 0, true, null);
            displayControlClass = loader.loadClass("com.android.server.display.DisplayControl");
            Method loadLibrary = Runtime.class.getDeclaredMethod(
                    "loadLibrary0", Class.class, String.class);
            loadLibrary.setAccessible(true);
            loadLibrary.invoke(Runtime.getRuntime(), displayControlClass, "android_servers");
        } catch (Throwable t) {
            displayControlClass = null;
        }
        return displayControlClass;
    }

    static IBinder[] getPhysicalDisplayTokens() {
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                Class<?> dc = resolveDisplayControlClass();
                if (dc != null) {
                    Method getIds = dc.getMethod("getPhysicalDisplayIds");
                    Method getToken = dc.getMethod("getPhysicalDisplayToken", long.class);
                    long[] ids = (long[]) getIds.invoke(null);
                    if (ids != null && ids.length > 0) {
                        IBinder[] tokens = new IBinder[ids.length];
                        int count = 0;
                        for (long id : ids) {
                            IBinder tok = (IBinder) getToken.invoke(null, id);
                            if (tok != null) {
                                tokens[count++] = tok;
                            }
                        }
                        if (count > 0) {
                            IBinder[] out = new IBinder[count];
                            System.arraycopy(tokens, 0, out, 0, count);
                            return out;
                        }
                    }
                }
            }
            Class<?> sc = Class.forName("android.view.SurfaceControl");
            try {
                Method getIds = sc.getMethod("getPhysicalDisplayIds");
                Method getToken = sc.getMethod("getPhysicalDisplayToken", long.class);
                long[] ids = (long[]) getIds.invoke(null);
                if (ids != null && ids.length > 0) {
                    IBinder[] out = new IBinder[ids.length];
                    for (int i = 0; i < ids.length; i++) {
                        out[i] = (IBinder) getToken.invoke(null, ids[i]);
                    }
                    return out;
                }
            } catch (NoSuchMethodException ignored) {
            }
            try {
                Method getInternal = sc.getMethod("getInternalDisplayToken");
                IBinder token = (IBinder) getInternal.invoke(null);
                if (token != null) {
                    return new IBinder[]{token};
                }
            } catch (NoSuchMethodException ignored) {
            }
        } catch (Throwable ignored) {
        }
        return new IBinder[0];
    }

    private static volatile double savedBrightnessRaw = -1.0;

    static boolean setScreenPowerMode(boolean on) {
        IBinder[] tokens = getPhysicalDisplayTokens();
        if (tokens.length == 0) {
            return false;
        }
        if (!on) {
            savedBrightnessRaw = readCurrentBrightnessRaw();
        }
        int mode = on ? POWER_MODE_NORMAL : POWER_MODE_OFF;
        boolean ok = false;
        try {
            Class<?> sc = Class.forName("android.view.SurfaceControl");
            Method setMode = sc.getMethod("setDisplayPowerMode", IBinder.class, int.class);
            for (IBinder token : tokens) {
                if (token != null) {
                    setMode.invoke(null, token, mode);
                    ok = true;
                }
            }
        } catch (Throwable ignored) {
        }
        if (on && ok) {
            // ColorOS 14+ (OnePlus/OPPO/Realme) leaves the physical MediaTek OLED backlight at 0 after
            // SurfaceControl.setDisplayPowerMode(NORMAL) AND ignores `cmd display set-brightness`!
            // Hardware-verified fix: inject KEYCODE_WAKEUP + real 1-step BRIGHTNESS_DOWN -> BRIGHTNESS_UP
            // pulse (or UP -> DOWN when near minimum), which forces OplusDisplayPowerController to commit
            // a fresh non-identical backlight write to HWC while restoring the exact original brightness!
            try {
                injectKey(KeyEvent.KEYCODE_WAKEUP, KeyEvent.ACTION_DOWN, 0);
                injectKey(KeyEvent.KEYCODE_WAKEUP, KeyEvent.ACTION_UP, 0);
                pokeUserActivity(true);
            } catch (Throwable ignored) {
            }
            final double prevRaw = savedBrightnessRaw;
            savedBrightnessRaw = -1.0;
            final DisplayMetricsInfo dm = getDisplayInfo();
            final int natW = Math.min(dm.width, dm.height);
            final int natH = Math.max(dm.width, dm.height);
            final int maxHz = dm.refreshRate;
            Thread wake = new Thread(() -> {
                try {
                    Thread.sleep(90);
                    final boolean nearMin = prevRaw >= 0.0 && prevRaw <= 40.0;
                    final int k1 = nearMin ? KeyEvent.KEYCODE_BRIGHTNESS_UP : KeyEvent.KEYCODE_BRIGHTNESS_DOWN;
                    final int k2 = nearMin ? KeyEvent.KEYCODE_BRIGHTNESS_DOWN : KeyEvent.KEYCODE_BRIGHTNESS_UP;
                    // Run real `input keyevent` (FLAG_FROM_SYSTEM + WAIT_FOR_FINISH) so ColorOS 14's
                    // OplusDisplayPowerController commits a fresh non-identical HWC OLED backlight write!
                    String cmd = "input keyevent " + k1 + " 2>/dev/null; "
                            + "sleep 0.15; "
                            + "input keyevent " + k2 + " 2>/dev/null; "
                            + "cmd display set-user-preferred-display-mode " + natW + " " + natH + " " + maxHz + " 0 2>/dev/null";
                    Runtime.getRuntime().exec(new String[]{"sh", "-c", cmd}).waitFor();
                } catch (Throwable ignored) {
                }
            }, "LanRemoteBacklightWake");
            wake.setDaemon(true);
            wake.start();
        }
        return ok;
    }

    private static double readCurrentBrightnessRaw() {
        try {
            java.lang.Process p = Runtime.getRuntime().exec(new String[]{
                    "sh", "-c", "settings get system screen_brightness 2>/dev/null"
            });
            byte[] buf = new byte[64];
            int n = p.getInputStream().read(buf);
            p.waitFor();
            if (n > 0) {
                return Double.parseDouble(new String(buf, 0, n).trim());
            }
        } catch (Throwable ignored) {
        }
        return -1.0;
    }

    static DisplayMetricsInfo getDisplayInfo() {
        try {
            Class<?> dmgClass = Class.forName("android.hardware.display.DisplayManagerGlobal");
            Object dmg = dmgClass.getMethod("getInstance").invoke(null);
            Object info = dmgClass.getMethod("getDisplayInfo", int.class).invoke(dmg, Display.DEFAULT_DISPLAY);
            if (info != null) {
                int w = info.getClass().getField("logicalWidth").getInt(info);
                int h = info.getClass().getField("logicalHeight").getInt(info);
                int rot = info.getClass().getField("rotation").getInt(info);
                int dpi = info.getClass().getField("logicalDensityDpi").getInt(info);
                int hz = 60;
                try {
                    // Read the MAXIMUM hardware supported refresh rate from DisplayInfo.supportedModes
                    // (NOT getRefreshRate(), which returns transient idle 60Hz under LTPO!)
                    Object modesObj = info.getClass().getField("supportedModes").get(info);
                    if (modesObj instanceof android.view.Display.Mode[]) {
                        for (android.view.Display.Mode m : (android.view.Display.Mode[]) modesObj) {
                            int r = Math.round(m.getRefreshRate());
                            if (r > hz) hz = r;
                        }
                    }
                } catch (Throwable ignored) {
                }
                if (hz <= 60) {
                    try {
                        Method getRr = info.getClass().getMethod("getRefreshRate");
                        Object rr = getRr.invoke(info);
                        if (rr instanceof Float) {
                            hz = Math.max(hz, Math.round((Float) rr));
                        }
                    } catch (Throwable ignored) {
                    }
                }
                hz = Math.max(60, Math.min(165, hz));
                if (w > 0 && h > 0) {
                    return new DisplayMetricsInfo(w, h, rot, dpi > 0 ? dpi : 420, hz);
                }
            }
        } catch (Throwable ignored) {
        }
        return new DisplayMetricsInfo(1080, 2400, 0, 420, 60);
    }

    static CaptureDisplay createCaptureDisplay(int srcW, int srcH, int encW, int encH, int dpi, Surface surface)
            throws Exception {
        // Android 14+ preferred path: DisplayManager.createVirtualDisplay(name, w, h, displayIdToMirror, surface)
        // Note: 4th parameter is displayIdToMirror (Display.DEFAULT_DISPLAY = 0), NOT dpi!
        try {
            Class<?> dmClass = Class.forName("android.hardware.display.DisplayManager");
            Method createVd = dmClass.getMethod(
                    "createVirtualDisplay", String.class, int.class, int.class, int.class, Surface.class);
            VirtualDisplay vd = (VirtualDisplay) createVd.invoke(
                    null, "LanRemotePhone", encW, encH, Display.DEFAULT_DISPLAY, surface);
            if (vd != null) {
                System.out.println("LanRemote PhoneDaemon capture via DisplayManager.createVirtualDisplay(display=0) "
                        + encW + "x" + encH);
                return new CaptureDisplay(vd, null);
            }
        } catch (Throwable dmErr) {
            System.err.println("DisplayManager.createVirtualDisplay fallback: " + dmErr);
        }
        // Fallback path for Android 11-13: SurfaceControl.createDisplay
        // On Android < 12 secure=true mirrors DRM/lockscreen under shell; on 12+ fallback to false if SecurityException.
        Class<?> sc = Class.forName("android.view.SurfaceControl");
        Method createDisplay = sc.getMethod("createDisplay", String.class, boolean.class);
        IBinder display;
        try {
            display = (IBinder) createDisplay.invoke(null, "LanRemotePhone", Build.VERSION.SDK_INT < 31);
        } catch (Throwable ignored) {
            display = (IBinder) createDisplay.invoke(null, "LanRemotePhone", false);
        }
        Method openTx = sc.getMethod("openTransaction");
        Method closeTx = sc.getMethod("closeTransaction");
        Method setSurface = sc.getMethod("setDisplaySurface", IBinder.class, Surface.class);
        Method setProj = sc.getMethod("setDisplayProjection", IBinder.class, int.class, Rect.class, Rect.class);
        Method setStack = sc.getMethod("setDisplayLayerStack", IBinder.class, int.class);
        openTx.invoke(null);
        try {
            setSurface.invoke(null, display, surface);
            setProj.invoke(null, display, 0, new Rect(0, 0, srcW, srcH), new Rect(0, 0, encW, encH));
            setStack.invoke(null, display, 0);
        } finally {
            closeTx.invoke(null);
        }
        System.out.println("LanRemote PhoneDaemon capture via SurfaceControl.createDisplay " + encW + "x" + encH);
        return new CaptureDisplay(null, display);
    }

    private static Object inputManagerInstance;
    private static Method injectInputMethod;
    private static Object powerManagerInstance;
    private static Method userActivityMethod;
    private static boolean powerManagerResolved;
    private static volatile long lastUserActivityMs = 0;

    /** Pre-resolves InputManager & PowerManager reflection at daemon startup so the very first touch has 0ms cold overhead. */
    static void warmup() {
        try { ensureInputManager(); } catch (Throwable ignored) {}
        try { ensurePowerManager(); } catch (Throwable ignored) {}
    }

    private static void ensurePowerManager() {
        if (powerManagerResolved) return;
        powerManagerResolved = true;
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            IBinder binder = (IBinder) sm.getMethod("getService", String.class).invoke(null, "power");
            if (binder == null) return;
            Class<?> stub = Class.forName("android.os.IPowerManager$Stub");
            powerManagerInstance = stub.getMethod("asInterface", IBinder.class).invoke(null, binder);
            for (Method m : powerManagerInstance.getClass().getMethods()) {
                if ("userActivity".equals(m.getName()) && m.getParameterTypes().length == 4) {
                    userActivityMethod = m;
                    break;
                }
            }
        } catch (Throwable ignored) {
        }
    }

    /**
     * Borrowed from scrcpy Device.keepActive(): signals PowerManager USER_ACTIVITY_EVENT_TOUCH
     * so HyperOS / ColorOS touch-boost governors keep Display 0 VSync & CPU/GPU awake at 120-144Hz.
     * Throttled to >=500ms so it never adds Binder overhead to the touch critical path.
     */
    static void pokeUserActivity(boolean force) {
        long now = SystemClock.uptimeMillis();
        if (!force && (now - lastUserActivityMs) < 500) {
            return;
        }
        lastUserActivityMs = now;
        ensurePowerManager();
        if (powerManagerInstance != null && userActivityMethod != null) {
            try {
                // userActivity(displayId=0, eventTime, event=USER_ACTIVITY_EVENT_TOUCH(2), flags=0)
                userActivityMethod.invoke(powerManagerInstance, Display.DEFAULT_DISPLAY, now, 2, 0);
            } catch (Throwable ignored) {
            }
        }
    }

    private static void ensureInputManager() throws Exception {
        if (injectInputMethod != null) {
            return;
        }
        if (Build.VERSION.SDK_INT >= 34) {
            try {
                Class<?> img = Class.forName("android.hardware.input.InputManagerGlobal");
                inputManagerInstance = img.getMethod("getInstance").invoke(null);
                injectInputMethod = img.getMethod("injectInputEvent", InputEvent.class, int.class);
                return;
            } catch (Throwable ignored) {
            }
        }
        Class<?> im = Class.forName("android.hardware.input.InputManager");
        inputManagerInstance = im.getMethod("getInstance").invoke(null);
        injectInputMethod = im.getMethod("injectInputEvent", InputEvent.class, int.class);
    }

    static void injectEvent(InputEvent event) {
        try {
            ensureInputManager();
            // 0 = INJECT_INPUT_EVENT_MODE_ASYNC
            injectInputMethod.invoke(inputManagerInstance, event, 0);
        } catch (Throwable ignored) {
        }
    }

    private static final MotionEvent.PointerProperties[] TOUCH_PROPS = new MotionEvent.PointerProperties[]{
            new MotionEvent.PointerProperties()
    };
    private static final MotionEvent.PointerCoords[] TOUCH_COORDS = new MotionEvent.PointerCoords[]{
            new MotionEvent.PointerCoords()
    };

    static synchronized void injectTouch(int action, int pointerId, float x, float y, long downTime) {
        injectTouch(action, pointerId, x, y, downTime, Display.DEFAULT_DISPLAY);
    }

    static synchronized void injectTouch(int action, int pointerId, float x, float y, long downTime, int displayId) {
        long now = SystemClock.uptimeMillis();
        TOUCH_PROPS[0].clear();
        TOUCH_PROPS[0].id = pointerId;
        TOUCH_PROPS[0].toolType = MotionEvent.TOOL_TYPE_FINGER;

        TOUCH_COORDS[0].clear();
        TOUCH_COORDS[0].x = x;
        TOUCH_COORDS[0].y = y;
        TOUCH_COORDS[0].pressure = (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) ? 0.0f : 1.0f;
        TOUCH_COORDS[0].size = 1.0f;

        MotionEvent ev = MotionEvent.obtain(
                downTime, now, action, 1, TOUCH_PROPS, TOUCH_COORDS,
                0, 0, 1.0f, 1.0f, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
        try {
            VirtualDisplayBridge.setInputDisplayId(ev, displayId);
            injectEvent(ev);
        } finally {
            ev.recycle();
        }
    }

    static void injectScroll(float x, float y, float vScroll) {
        injectScroll(x, y, vScroll, Display.DEFAULT_DISPLAY);
    }

    static void injectScroll(float x, float y, float vScroll, int displayId) {
        long now = SystemClock.uptimeMillis();
        MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[1];
        props[0] = new MotionEvent.PointerProperties();
        props[0].id = 0;
        props[0].toolType = MotionEvent.TOOL_TYPE_MOUSE;

        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[1];
        coords[0] = new MotionEvent.PointerCoords();
        coords[0].x = x;
        coords[0].y = y;
        coords[0].setAxisValue(MotionEvent.AXIS_VSCROLL, vScroll);

        MotionEvent ev = MotionEvent.obtain(
                now, now, MotionEvent.ACTION_SCROLL, 1, props, coords,
                0, 0, 1.0f, 1.0f, 0, 0, InputDevice.SOURCE_MOUSE, 0);
        try {
            VirtualDisplayBridge.setInputDisplayId(ev, displayId);
            injectEvent(ev);
        } finally {
            ev.recycle();
        }
    }

    static void injectKey(int keyCode, int action, int metaState) {
        injectKey(keyCode, action, metaState, Display.DEFAULT_DISPLAY);
    }

    static void injectKey(int keyCode, int action, int metaState, int displayId) {
        long now = SystemClock.uptimeMillis();
        KeyEvent ev = new KeyEvent(
                now, now, action, keyCode, 0, metaState,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, KeyEvent.FLAG_FROM_SYSTEM, InputDevice.SOURCE_KEYBOARD);
        VirtualDisplayBridge.setInputDisplayId(ev, displayId);
        injectEvent(ev);
    }

    static void setClipboardText(String text) {
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            IBinder binder = (IBinder) sm.getMethod("getService", String.class).invoke(null, "clipboard");
            if (binder == null) {
                return;
            }
            Class<?> stub = Class.forName("android.content.IClipboard$Stub");
            IInterface svc = (IInterface) stub.getMethod("asInterface", IBinder.class).invoke(null, binder);
            ClipData clip = ClipData.newPlainText("LanRemote", text);
            for (Method m : svc.getClass().getMethods()) {
                if (!m.getName().equals("setPrimaryClip")) {
                    continue;
                }
                Class<?>[] p = m.getParameterTypes();
                if (p.length == 5 && p[0] == ClipData.class) {
                    // Android 14+ (ClipData, callingPackage, attributionTag, userId, deviceId)
                    m.invoke(svc, clip, "com.android.shell", null, 0, 0);
                    return;
                } else if (p.length == 4 && p[0] == ClipData.class) {
                    m.invoke(svc, clip, "com.android.shell", null, 0);
                    return;
                } else if (p.length == 3 && p[0] == ClipData.class) {
                    m.invoke(svc, clip, "com.android.shell", 0);
                    return;
                } else if (p.length == 2 && p[0] == ClipData.class) {
                    m.invoke(svc, clip, "com.android.shell");
                    return;
                }
            }
        } catch (Throwable ignored) {
        }
    }
}
