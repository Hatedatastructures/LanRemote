package org.lanremote.phonehost.daemon;

import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.Arrays;

/** Loopback-only wire-format check with lr_phone_udp_tests. No phone or application identity involved. */
public final class PhoneMediaLoop {
    public static void main(String[] args) throws Exception {
        InetAddress local = InetAddress.getByName("127.0.0.1");
        try (ServerSocket server = new ServerSocket(0, 1, local)) {
            server.setSoTimeout(5000);
            Process client = new ProcessBuilder(args[0], Integer.toString(server.getLocalPort())).inheritIO().start();
            try (Socket channel = server.accept(); MediaDatagrams path = new MediaDatagrams(local, local)) {
                channel.setSoTimeout(5000);
                channel.getOutputStream().write(path.offer());
                path.verifyPeer();
                if (channel.getInputStream().read() != '2') throw new AssertionError("probe");
                path.confirm();
                if (!path.ready()) throw new AssertionError("confirmation");
                byte[] key = new byte[100000];
                key[0] = 2;
                key[key.length-1] = 42;
                byte[] config = new byte[64];
                config[0] = 1;
                path.send(MediaDatagrams.VIDEO, key, key.length, config);
                path.send(MediaDatagrams.AUDIO, new byte[1923], 1923, null);
                path.pulse();
                byte[] frame = new byte[35000];
                for (int i = 0; i < 144; ++i) {
                    Arrays.fill(frame, (byte) i);
                    frame[0] = 0;
                    path.send(MediaDatagrams.VIDEO, frame, frame.length, null);
                    Thread.sleep(6);
                }
                if (channel.getInputStream().read() != '0' || client.waitFor()!=0) throw new AssertionError("video");
            } finally {
                if (client.isAlive()) client.destroyForcibly();
            }
        }
    }
}
