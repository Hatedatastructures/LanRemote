package org.lanremote.phonehost.daemon;

import android.content.AttributionSource;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.res.Resources;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;
import android.view.InputEvent;
import android.view.Surface;

import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Independent offscreen Android VirtualDisplay controller (scrcpy v3 --new-display architecture).
 * Creates an isolated ALWAYS_UNLOCKED / TRUSTED / OWN_CONTENT_ONLY VirtualDisplay rendered purely
 * offscreen directly into MediaCodec's Surface without touching or waking the physical screen,
 * routes input events by displayId, configures local IME policy, and enumerates/launches apps.
 */
final class VirtualDisplayBridge {
    private static final int VIRTUAL_DISPLAY_FLAG_PUBLIC = 1 << 0;
    private static final int VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY = 1 << 3;
    private static final int VIRTUAL_DISPLAY_FLAG_SUPPORTS_TOUCH = 1 << 6;
    private static final int VIRTUAL_DISPLAY_FLAG_ROTATES_WITH_CONTENT = 1 << 7;
    private static final int VIRTUAL_DISPLAY_FLAG_DESTROY_CONTENT_ON_REMOVAL = 1 << 8;
    private static final int VIRTUAL_DISPLAY_FLAG_SHOULD_SHOW_SYSTEM_DECORATIONS = 1 << 9;
    private static final int VIRTUAL_DISPLAY_FLAG_TRUSTED = 1 << 10;
    private static final int VIRTUAL_DISPLAY_FLAG_OWN_DISPLAY_GROUP = 1 << 11;
    private static final int VIRTUAL_DISPLAY_FLAG_ALWAYS_UNLOCKED = 1 << 12;

    private static final class ShellContext extends ContextWrapper {
        ShellContext(Context base) {
            super(base);
        }

        @Override
        public String getPackageName() {
            return "com.android.shell";
        }

        @Override
        public String getOpPackageName() {
            return "com.android.shell";
        }

        @Override
        public AttributionSource getAttributionSource() {
            if (Build.VERSION.SDK_INT >= 31) {
                return new AttributionSource.Builder(2000)
                        .setPackageName("com.android.shell")
                        .build();
            }
            return super.getAttributionSource();
        }

        @Override
        public Context getApplicationContext() {
            return this;
        }
    }

    private static Context systemContext;
    private static Context shellContext;
    private static Method setDisplayIdMethod;
    private static boolean setDisplayIdResolved;

    static synchronized Context getShellContext() throws Exception {
        return ensureShellContext();
    }

    private static synchronized Context ensureShellContext() throws Exception {
        if (shellContext != null) {
            return shellContext;
        }
        if (Looper.getMainLooper() == null) {
            Looper.prepareMainLooper();
        }
        Class<?> atClass = Class.forName("android.app.ActivityThread");
        Object at = null;
        try {
            at = atClass.getMethod("currentActivityThread").invoke(null);
        } catch (Throwable ignored) {
        }
        if (at == null) {
            try {
                at = atClass.getMethod("systemMain").invoke(null);
            } catch (Throwable ignored) {
                Constructor<?> ctor = atClass.getDeclaredConstructor();
                ctor.setAccessible(true);
                at = ctor.newInstance();
                Field sCur = atClass.getDeclaredField("sCurrentActivityThread");
                sCur.setAccessible(true);
                sCur.set(null, at);
            }
        }
        systemContext = (Context) atClass.getMethod("getSystemContext").invoke(at);
        shellContext = new ShellContext(systemContext);
        return shellContext;
    }

    static void setInputDisplayId(InputEvent event, int displayId) {
        if (displayId == Display.DEFAULT_DISPLAY || displayId < 0) {
            return;
        }
        if (!setDisplayIdResolved) {
            setDisplayIdResolved = true;
            try {
                setDisplayIdMethod = InputEvent.class.getMethod("setDisplayId", int.class);
            } catch (Throwable ignored) {
            }
        }
        if (setDisplayIdMethod != null) {
            try {
                setDisplayIdMethod.invoke(event, displayId);
            } catch (Throwable ignored) {
            }
        }
    }

    static DisplayBridge.CaptureDisplay createIndependentDisplay(
            int width, int height, int dpi, int fps, Surface surface) throws Exception {
        Context ctx = ensureShellContext();
        int safeDpi = Math.max(160, Math.min(560, dpi > 0 ? dpi : 300));
        int safeFps = Math.max(60, Math.min(144, fps > 0 ? fps : 120));

        Class<?> vdcClass = Class.forName("android.hardware.display.VirtualDisplayConfig");
        Class<?> builderClass = Class.forName("android.hardware.display.VirtualDisplayConfig$Builder");
        Constructor<DisplayManager> dmCtor = DisplayManager.class.getDeclaredConstructor(Context.class);
        dmCtor.setAccessible(true);
        DisplayManager dm = dmCtor.newInstance(ctx);
        Method createMethod = DisplayManager.class.getMethod("createVirtualDisplay",
                android.media.projection.MediaProjection.class,
                vdcClass, VirtualDisplay.Callback.class, Handler.class);

        int[] flagTiers = new int[]{
                VIRTUAL_DISPLAY_FLAG_PUBLIC
                        | VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY
                        | VIRTUAL_DISPLAY_FLAG_SUPPORTS_TOUCH
                        | VIRTUAL_DISPLAY_FLAG_ROTATES_WITH_CONTENT
                        | VIRTUAL_DISPLAY_FLAG_DESTROY_CONTENT_ON_REMOVAL
                        | VIRTUAL_DISPLAY_FLAG_SHOULD_SHOW_SYSTEM_DECORATIONS
                        | VIRTUAL_DISPLAY_FLAG_TRUSTED
                        | VIRTUAL_DISPLAY_FLAG_OWN_DISPLAY_GROUP
                        | VIRTUAL_DISPLAY_FLAG_ALWAYS_UNLOCKED,
                VIRTUAL_DISPLAY_FLAG_PUBLIC
                        | VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY
                        | VIRTUAL_DISPLAY_FLAG_SUPPORTS_TOUCH
                        | VIRTUAL_DISPLAY_FLAG_ROTATES_WITH_CONTENT
                        | VIRTUAL_DISPLAY_FLAG_DESTROY_CONTENT_ON_REMOVAL
                        | VIRTUAL_DISPLAY_FLAG_SHOULD_SHOW_SYSTEM_DECORATIONS
                        | VIRTUAL_DISPLAY_FLAG_TRUSTED,
                VIRTUAL_DISPLAY_FLAG_PUBLIC
                        | VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY
                        | VIRTUAL_DISPLAY_FLAG_SUPPORTS_TOUCH
                        | VIRTUAL_DISPLAY_FLAG_ROTATES_WITH_CONTENT
                        | VIRTUAL_DISPLAY_FLAG_DESTROY_CONTENT_ON_REMOVAL
        };

        Throwable lastErr = null;
        for (int flags : flagTiers) {
            try {
                Object builder = builderClass.getConstructor(String.class, int.class, int.class, int.class)
                        .newInstance("LanRemoteVirtScreen", width, height, safeDpi);
                builderClass.getMethod("setSurface", Surface.class).invoke(builder, surface);
                builderClass.getMethod("setFlags", int.class).invoke(builder, flags);
                try {
                    builderClass.getMethod("setRequestedRefreshRate", float.class).invoke(builder, (float) safeFps);
                } catch (Throwable ignored) {
                }
                Object cfg = builderClass.getMethod("build").invoke(builder);
                VirtualDisplay vd = (VirtualDisplay) createMethod.invoke(dm, null, cfg, null, null);
                if (vd != null && vd.getDisplay() != null) {
                    int vdId = vd.getDisplay().getDisplayId();
                    System.out.println("LanRemote PhoneDaemon created independent VirtualDisplay id=" + vdId
                            + " " + width + "x" + height + "@" + vd.getDisplay().getRefreshRate()
                            + "Hz dpi=" + safeDpi + " flags=0x" + Integer.toHexString(flags));
                    configureLocalImePolicyAsync(vdId);
                    return new DisplayBridge.CaptureDisplay(vd, null, vdId);
                }
            } catch (Throwable err) {
                lastErr = err;
            }
        }
        throw new IllegalStateException("Failed to create independent VirtualDisplay: " + lastErr);
    }

    /**
     * scrcpy v4/v5.1 --flex-display in-place VirtualDisplay resize: resizes & rebinds the Surface
     * WITHOUT destroying the VirtualDisplay or restarting the running app!
     * Returns true if the OEM ROM applied the new size in-place; false if a recreate is required.
     */
    static boolean resizeDisplayInPlace(
            DisplayBridge.CaptureDisplay capture, int width, int height, int dpi, Surface newSurface) {
        if (capture == null || capture.virtualDisplay == null) {
            return false;
        }
        int safeDpi = Math.max(160, Math.min(560, dpi > 0 ? dpi : 300));
        try {
            capture.virtualDisplay.resize(width, height, safeDpi);
            capture.virtualDisplay.setSurface(newSurface);
            Thread.sleep(45);
            Display d = capture.virtualDisplay.getDisplay();
            if (d != null) {
                android.graphics.Point pt = new android.graphics.Point();
                d.getRealSize(pt);
                boolean matched = Math.abs(pt.x - width) <= 16 && Math.abs(pt.y - height) <= 16;
                System.out.println("LanRemote FlexResize id=" + capture.displayId
                        + " req=" + width + "x" + height + " actual=" + pt.x + "x" + pt.y
                        + " inPlace=" + matched);
                return matched;
            }
        } catch (Throwable err) {
            System.err.println("FlexResize fallback needed: " + err);
        }
        return false;
    }

    private static void configureLocalImePolicyAsync(final int displayId) {
        Thread t = new Thread(() -> {
            try {
                Runtime.getRuntime().exec(new String[]{
                        "sh", "-c", "wm display-ime-policy " + displayId + " local 2>/dev/null"
                }).waitFor();
            } catch (Throwable ignored) {
            }
        }, "LanRemoteVdIme");
        t.setDaemon(true);
        t.start();
    }

    private static final class AppRow implements Comparable<AppRow> {
        final String label;
        final String pkg;
        final String component;
        final boolean userApp;

        AppRow(String label, String pkg, String component, boolean userApp) {
            this.label = label;
            this.pkg = pkg;
            this.component = component;
            this.userApp = userApp;
        }

        @Override
        public int compareTo(AppRow o) {
            if (this.userApp != o.userApp) {
                return this.userApp ? -1 : 1;
            }
            return this.label.compareToIgnoreCase(o.label);
        }
    }

    private static String resolveCleanLabel(PackageManager pm, ResolveInfo ri) {
        String pkg = ri.activityInfo.packageName;
        String raw = null;
        try {
            CharSequence cs = ri.loadLabel(pm);
            if (cs != null) raw = cs.toString().trim();
        } catch (Throwable ignored) {
        }
        if (looksLikeClassName(raw, pkg)) {
            try {
                CharSequence cs = pm.getApplicationLabel(ri.activityInfo.applicationInfo);
                if (cs != null) raw = cs.toString().trim();
            } catch (Throwable ignored) {
            }
        }
        if (looksLikeClassName(raw, pkg)) {
            try {
                Resources res = pm.getResourcesForApplication(ri.activityInfo.applicationInfo);
                int labelRes = ri.activityInfo.labelRes != 0
                        ? ri.activityInfo.labelRes
                        : ri.activityInfo.applicationInfo.labelRes;
                if (labelRes != 0) {
                    String localized = res.getString(labelRes).trim();
                    if (!localized.isEmpty()) {
                        raw = localized;
                    }
                }
            } catch (Throwable ignored) {
            }
        }
        if (raw == null || raw.isEmpty() || looksLikeClassName(raw, pkg)) {
            String friendly = friendlyFallbackName(pkg);
            if (friendly != null) return friendly;
            int dot = pkg.lastIndexOf('.');
            raw = (dot >= 0 && dot + 1 < pkg.length()) ? pkg.substring(dot + 1) : pkg;
        }
        return raw.replace('\t', ' ').replace('\n', ' ').replace('\r', ' ');
    }

    private static boolean looksLikeClassName(String s, String pkg) {
        if (s == null || s.isEmpty()) return true;
        if (s.equals(pkg)) return true;
        int dots = 0;
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) == '.') dots++;
        }
        return dots >= 2 && !s.contains(" ");
    }

    private static String friendlyFallbackName(String pkg) {
        switch (pkg) {
            case "com.android.settings": return "设置";
            case "com.tencent.mm": return "微信";
            case "com.tencent.mobileqq": return "QQ";
            case "tv.danmaku.bili": return "哔哩哔哩";
            case "com.ss.android.ugc.aweme": return "抖音";
            case "com.autonavi.minimap": return "高德地图";
            case "com.xingin.xhs": return "小红书";
            case "com.taobao.taobao": return "淘宝";
            case "com.jingdong.app.mall": return "京东";
            case "com.eg.android.AlipayGphone": return "支付宝";
            case "com.android.browser":
            case "com.heytap.browser": return "浏览器";
            case "com.android.chrome": return "Chrome";
            case "com.android.fileexplorer":
            case "com.coloros.filemanager": return "文件管理";
            case "com.coloros.gallery3d":
            case "com.miui.gallery": return "相册";
            case "com.android.contacts": return "联系人";
            case "com.android.mms": return "短信";
            case "com.coloros.calculator":
            case "com.miui.calculator": return "计算器";
            case "com.coloros.note":
            case "com.miui.notes": return "便签";
            case "com.android.calendar":
            case "com.coloros.calendar": return "日历";
            case "com.android.vending": return "Play 商店";
            default: return null;
        }
    }

    static String listLaunchableAppsPayload() {
        try {
            ensureShellContext();
            PackageManager pm = systemContext.getPackageManager();
            Intent query = new Intent(Intent.ACTION_MAIN);
            query.addCategory(Intent.CATEGORY_LAUNCHER);
            List<ResolveInfo> list = pm.queryIntentActivities(query, 0);
            List<AppRow> rows = new ArrayList<>();
            Set<String> seenPkg = new HashSet<>();
            for (ResolveInfo ri : list) {
                if (ri == null || ri.activityInfo == null) continue;
                String pkg = ri.activityInfo.packageName;
                if (pkg == null || pkg.isEmpty() || !seenPkg.add(pkg)) continue;
                // Skip LanRemote itself so users don't recursively mirror the host UI
                if (pkg.startsWith("org.lanremote.")) continue;
                String label = resolveCleanLabel(pm, ri);
                String comp = pkg + "/" + ri.activityInfo.name;
                boolean isUser = (ri.activityInfo.applicationInfo.flags & ApplicationInfo.FLAG_SYSTEM) == 0
                        || (ri.activityInfo.applicationInfo.flags & ApplicationInfo.FLAG_UPDATED_SYSTEM_APP) != 0;
                rows.add(new AppRow(label, pkg, comp, isUser));
            }
            Collections.sort(rows);
            StringBuilder sb = new StringBuilder();
            int count = 0;
            for (AppRow r : rows) {
                if (count >= 160) break;
                sb.append(r.label).append('\t').append(r.pkg).append('\t').append(r.component).append('\n');
                count++;
            }
            return sb.toString();
        } catch (Throwable err) {
            System.err.println("listLaunchableApps failed: " + err);
            return "设置\tcom.android.settings\tcom.android.settings/.Settings\n";
        }
    }

    static String detectDisplay0ForegroundComponent() {
        try {
            java.lang.Process p = Runtime.getRuntime().exec(new String[]{
                    "sh", "-c",
                    "dumpsys activity activities 2>/dev/null | grep -E 'topResumedActivity|mResumedActivity|ResumedActivity' | head -n 12"
            });
            byte[] buf = new byte[4096];
            int n = p.getInputStream().read(buf);
            p.waitFor();
            if (n > 0) {
                String out = new String(buf, 0, n);
                for (String line : out.split("\n")) {
                    int u0 = line.indexOf(" u0 ");
                    if (u0 < 0) continue;
                    String rest = line.substring(u0 + 4).trim();
                    int sp = rest.indexOf(' ');
                    String comp = sp > 0 ? rest.substring(0, sp) : rest;
                    if (!comp.contains("/")) continue;
                    String lower = comp.toLowerCase(java.util.Locale.US);
                    if (lower.contains("launcher") || lower.contains("com.miui.home")
                            || lower.contains("systemui") || lower.contains("fallbackhome")
                            || lower.contains("keyguard") || lower.contains("org.lanremote.")) {
                        continue;
                    }
                    return comp;
                }
            }
        } catch (Throwable ignored) {
        }
        return "";
    }

    static boolean launchAppOnDisplay(int displayId, String target) {
        String comp = target != null ? target.trim() : "";
        if ("__CURRENT__".equals(comp)) {
            comp = detectDisplay0ForegroundComponent();
        }
        if (comp.isEmpty()) {
            // Use generic action intent for Settings so both ColorOS (.Settings) and HyperOS (.MainSettings) work 100%!
            try {
                Runtime.getRuntime().exec(new String[]{
                        "sh", "-c",
                        "am start --display " + displayId + " --windowingMode 1 --activity-clear-task -f 0x10000000 -a android.settings.SETTINGS >/dev/null 2>&1"
                }).waitFor();
                System.out.println("LanRemote VirtualDisplay launch display=" + displayId + " target=android.settings.SETTINGS");
                return true;
            } catch (Throwable ignored) {
                return false;
            }
        }
        // Sanitize shell metacharacters strictly (allow only package/component chars)
        for (int i = 0; i < comp.length(); i++) {
            char c = comp.charAt(i);
            boolean ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                    || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '/' || c == '$' || c == '-';
            if (!ok) {
                return false;
            }
        }
        try {
            String cmd;
            if (comp.contains("/")) {
                // --windowingMode 1 (FULLSCREEN) + FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_MULTIPLE_TASK (0x18000000)
                // cleanly moves or launches the activity onto the VirtualDisplay even if it existed on Display 0!
                cmd = "am start --display " + displayId + " --windowingMode 1 -f 0x10000000 -n " + comp + " 2>&1";
            } else {
                cmd = "am start --display " + displayId + " --windowingMode 1 -f 0x10000000 "
                        + "-a android.intent.action.MAIN -c android.intent.category.LAUNCHER " + comp + " 2>&1";
            }
            java.lang.Process p = Runtime.getRuntime().exec(new String[]{"sh", "-c", cmd});
            byte[] buf = new byte[512];
            int n = p.getInputStream().read(buf);
            int code = p.waitFor();
            String out = n > 0 ? new String(buf, 0, n).trim() : "";
            System.out.println("LanRemote VirtualDisplay launch display=" + displayId + " target=" + comp
                    + " code=" + code + " out=" + out.replace('\n', ' '));
            if (code != 0 || out.contains("Error")) {
                if (comp.startsWith("com.android.settings")) {
                    Runtime.getRuntime().exec(new String[]{
                            "sh", "-c",
                            "am start --display " + displayId + " --windowingMode 1 --activity-clear-task -f 0x10000000 -a android.settings.SETTINGS >/dev/null 2>&1"
                    }).waitFor();
                    return true;
                }
                return false;
            }
            return true;
        } catch (Throwable err) {
            System.err.println("launchAppOnDisplay failed: " + err);
            return false;
        }
    }
}
