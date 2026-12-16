package org.lanremote.phonehost.daemon;

import java.io.ByteArrayOutputStream;
import java.lang.reflect.Field;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.util.Random;

/** Desktop JVM tests with loopback-only IPC and an in-memory encoder queue. */
public final class PhoneTransportTest {
    private static Field field(Class<?> owner, String name) throws Exception {
        Field field = owner.getDeclaredField(name);
        field.setAccessible(true);
        return field;
    }

    private static Field transport(String name) throws Exception {
        return field(DirectTransport.class, name);
    }

    private static boolean push(int flags, int id) {
        ByteBuffer buffer = ByteBuffer.wrap(new byte[]{0, (byte) id});
        return DirectTransport.enqueueVideoFrame(flags, 1920, 1080, 0, id * 10000L, buffer, 1, 1,
                (flags & 1) != 0, (flags & 2) != 0);
    }

    private static void check(boolean condition) {
        if (!condition) throw new AssertionError("unexpected video queue state");
    }

    private static void expect(int... ids) throws Exception {
        Object[] slots = (Object[]) transport("VIDEO_SLOTS").get(null);
        int read = transport("ringReadIdx").getInt(null);
        for (int i = 0; i < slots.length; ++i) {
            Object slot = slots[(read + i) % slots.length];
            check(field(slot.getClass(), "ready").getBoolean(slot) == (i < ids.length));
            if (i < ids.length) {
                byte[] payload = (byte[]) field(slot.getClass(), "payload").get(slot);
                check(Byte.toUnsignedInt(payload[14]) == ids[i]);
            }
        }
    }

    // 46276e4 / 97eed31. Preserve raw backlight levels and exercise panel-rate changes at high refresh.
    private static void panelProperties(Random random) {
        for (int trial = 0; trial < 4096; ++trial) {
            float value = Float.intBitsToFloat(random.nextInt());
            check(Float.isNaN(TemporaryDim.restoreLevel(false, value)));
            float restored = TemporaryDim.restoreLevel(true, value);
            if (Float.isFinite(value) && value > 1) check(restored == value);
            else check(Float.isNaN(restored));

            int width = 320 + random.nextInt(3521);
            int height = 320 + random.nextInt(3521);
            int fps = 60 + random.nextInt(85);
            int rate = VideoBudget.initialRate(true, width, height, fps, 36_000_000);
            check(rate == VideoBudget.initialRate(true, height, width, fps, 36_000_000));
            check(rate == (fps >= 120 && width * height > 4_000_000 ? 48_000_000 : 36_000_000));
            int dimmed = VideoBudget.panelRate(rate, true);
            check(dimmed <= rate && dimmed >= 18_000_000);
            check(VideoBudget.panelRate(rate, false) == rate);
            VideoBudget budget = new VideoBudget(rate);
            long start = 1L + random.nextInt(2_000_000);
            check(budget.observe(start, 100, true, true) == rate * 4 / 5);
            check(budget.observe(start + random.nextInt(750_000), 100, true, true) == 0);
            check(budget.observe(start + 750_000, 100, true, true) == rate * 16 / 25);
        }
    }

    // 9ce60ea / 0903149. A new config replaces the old GOP. Only the latest four audio chunks survive.
    private static void queueProperties(Random random) throws Exception {
        byte[][] audio = (byte[][]) transport("AUDIO_BUFS").get(null);
        Field read = transport("audioReadIdx");
        for (int trial = 0; trial < 512; ++trial) {
            int config = random.nextInt(256);
            check(!push(1, config));
            for (int key = 0; key < 1 + (trial % 7); ++key) {
                int id = random.nextInt(256);
                check(!push(2, id));
                expect(config, id);
            }
            byte[] data = {(byte) trial};
            DirectTransport.enqueueAudioFrame(data, data.length);
            data[0] ^= 1;
            for (int i = 0; i < Math.min(4, trial + 1); ++i) {
                int slot = (read.getInt(null) + i) % audio.length;
                check(audio[slot][0] == (byte) (Math.max(0, trial - 3) + i));
            }
        }
    }

    private static void ipcProperties() throws Exception {
        int fallback = PhoneDaemonMain.ipcPort(null);
        check(fallback == 45866 && PhoneDaemonMain.ipcPort(new String[0]) == fallback);
        for (String input : new String[]{"", "--probe", "65536", "65535 ", "4294967296", "-1"}) {
            check(PhoneDaemonMain.ipcPort(new String[]{input}) == fallback);
        }
        for (int i = 0; i <= 65535; ++i) {
            check(PhoneDaemonMain.ipcPort(new String[]{Integer.toString(i), "ignored"})
                == (i > 1024 ? i : fallback));
        }
        InetAddress local = InetAddress.getByName("127.0.0.1");
        try (ServerSocket server = new ServerSocket(0, 4, local)) {
            server.setSoTimeout(3000);
            for (int i = 0; i < 32; ++i) {
                try (Socket caller = PhoneDaemonMain.openIpc(server.getLocalPort());
                     Socket receiver = server.accept()) {
                    receiver.setSoTimeout(3000);
                    check(caller.getInetAddress().equals(local) && receiver.getInetAddress().equals(local));
                    if ((i & 1) != 0) caller.getOutputStream().write(i);
                    caller.shutdownOutput();
                    check(receiver.getInputStream().read() == ((i & 1) != 0 ? i : -1));
                    check(receiver.getInputStream().read() == -1);
                }
            }
        }
        System.out.println("IPC port range and 32 IPv4 loopback reconnects passed");
    }

    public static void main(String[] args) throws Exception {
        ipcProperties();
        Random random = new Random(0x4c523532L);
        panelProperties(random);
        check(TemporaryDim.restoreLevel(true, 5899f) == 5899f);
        check(TemporaryDim.restoreLevel(true, 4f) == 4f);
        check(Float.isNaN(TemporaryDim.restoreLevel(false, 5899f)));
        check(Float.isNaN(TemporaryDim.restoreLevel(true, Float.NaN)));
        check(Float.isNaN(TemporaryDim.restoreLevel(true, 0.8f)));
        check(VideoBudget.initialRate(true, 2880, 1800, 144, 36000000) == 48000000);
        check(VideoBudget.panelRate(36000000, true) == 24000000);
        check(VideoBudget.panelRate(28000000, true) == 18666666);
        check(VideoBudget.panelRate(14000000, true) == 14000000);
        check(VideoBudget.panelRate(36000000, false) == 36000000);
        check(VideoBudget.initialRate(false, 1240, 2768, 120, 36000000) == 28000000);
        check(VideoBudget.mirrorRate(28000000, true, false, false) == 15000000);
        check(VideoBudget.mirrorRate(12000000, true, false, false) == 12000000);
        check(VideoBudget.mirrorRate(36000000, false, true, false) == 40000000);
        check(VideoBudget.mirrorRate(36000000, false, true, true) == 38000000);
        VideoBudget burst = new VideoBudget(40000000);
        check(burst.observe(1000000, 20000, false, true) == 32000000);
        check(burst.observe(1000001, 20000, true, true) == 0);
        check(burst.observe(1749999, 20000, true, true) == 0);
        check(burst.observe(1750000, 20000, false, true) == 25600000);
        check(burst.observe(2500000, 20000, false, true) == 20480000);
        check(burst.observe(3250000, 20000, false, true) == 20000000);
        check(burst.observe(4000000, 20000, false, true) == 0);
        check(VideoBudget.mirrorRate(28000000, false, true, false) == 28000000);
        check(VideoBudget.mirrorRate(36000000, false, false, false) == 36000000);
        MirrorBacklog workload = new MirrorBacklog();
        for (long now = 2000000; now <= 3000000; now += 10000) {
            check(!workload.shouldLimitInput(now, now - (now % 100000 == 0 ? 80000 : 30000)));
        }
        for (long now = 3010000; now < 3500000; now += 10000) {
            check(!workload.shouldLimitInput(now, now - 70000));
        }
        check(workload.shouldLimitInput(3500000, 3430000));
        check(!workload.shouldLimitInput(3600000, 1000));
        VideoBudget nativeRate = new VideoBudget(48000000);
        for (int i = 0; i <= 50; ++i) {
            check(nativeRate.observe(1L + 10000L * i, 100000, false) == 0);
        }
        for (int i = 51; i < 100; ++i) {
            check(nativeRate.observe(1L + 10000L * i, 100000, false) == 0);
        }
        check(nativeRate.observe(1000001, 100000, false) == 38400000);
        VideoBudget budget = new VideoBudget(36000000);
        int latest = 0;
        for (int i = 0; i <= 50; ++i) {
            latest = budget.observe(1L + 10000L * i, 16000, i < 6);
        }
        check(latest == 28800000);
        for (int i = 51; i <= 300; ++i) {
            latest = budget.observe(1L + 10000L * i, 16000, false);
        }
        check(latest == 30800000);
        check(MirrorBacklog.nextLimit(2880, 1800) == 2304);
        check(MirrorBacklog.nextLimit(1440, 2304) == 1920);
        check(MirrorBacklog.nextLimit(856, 1920) == 0);
        MirrorBacklog backlog = new MirrorBacklog();
        for (long now = 2000000; now < 3000000; now += 10000) {
            check(!backlog.overloaded(now, now - 30000));
        }
        check(!backlog.overloaded(3090000, 2975000));
        check(!backlog.overloaded(3100000, 3070000));
        for (long now = 3200000; now < 3450000; now += 10000) {
            check(!backlog.overloaded(now, now - 125000));
        }
        check(backlog.overloaded(3450000, 3325000));
        check(!backlog.overloaded(3460000, 1000));
        try (Socket socket = new Socket()) {
            transport("activeSocket").set(null, socket);
            transport("activeRawOut").set(null, new ByteArrayOutputStream());
            DirectTransport.enqueueControlReply(0x12, new byte[]{0}, 1);
            DirectTransport.enqueueControlReply(0x15, new byte[]{1}, 1);
            DirectTransport.enqueueControlReply(0x1a, new byte[]{2}, 1);
            DirectTransport.enqueueControlReply(0x12, new byte[]{1}, 1);
            java.util.ArrayDeque<?> replies = (java.util.ArrayDeque<?>) transport("replies").get(null);
            check(replies.size() == 3);
            for (int type : new int[]{0x15, 0x1a, 0x12}) {
                Object item = replies.removeFirst();
                check(field(item.getClass(), "type").getInt(item) == type);
            }
            check(!push(1, 1) && !push(2, 2));
            long start = System.nanoTime();
            check(push(0, 3));
            double waitMs = (System.nanoTime() - start) / 1e6;
            System.out.printf("full ring wait %.2f ms%n", waitMs);
            check(waitMs < 150);
            expect(1);
            check(!push(2, 4));
            expect(1, 4);
            check(!push(2, 5));
            expect(1, 5);
            check(!push(1, 6));
            expect(6);
            check(!push(2, 7));
            expect(6, 7);
            Object[] slots = (Object[]) transport("VIDEO_SLOTS").get(null);
            field(slots[0].getClass(), "ready").setBoolean(slots[0], false);
            transport("ringReadIdx").setInt(null, 1);
            check(!push(0, 8));
            expect(7, 8);
            check(push(0, 9));
            expect();
            check(!push(2, 10));
            expect(10);
            queueProperties(random);
            System.out.println("config retention, wrap-around, sync recovery passed");
        }
    }
}
