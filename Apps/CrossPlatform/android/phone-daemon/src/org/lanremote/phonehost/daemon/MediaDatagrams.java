package org.lanremote.phonehost.daemon;

import java.io.Closeable;
import java.io.IOException;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.Arrays;
import javax.crypto.Cipher;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/** One authenticated direct connection. A single TX thread owns the cipher and packet scratch. */
final class MediaDatagrams implements Closeable {
    static final int CONTROL = 0x1a;
    static final int BUNDLE = 0x1b;
    static final int AUDIO = 0x18;
    static final int VIDEO = 0x11;
    static final int SHARD = 1200;
    static final int GROUP = 8;
    static final int LIMIT = 2 * 1024 * 1024;
    private static final int HEADER = 16;
    private final DatagramChannel channel;
    private final DatagramSocket socket;
    private final InetAddress peer;
    private final byte[] challenge = new byte[32];
    private final SecretKeySpec key;
    private final Cipher cipher;
    private final byte[] nonce = new byte[12];
    private final ByteBuffer wire = ByteBuffer.allocateDirect(HEADER + SHARD);
    private final byte[] parity = new byte[SHARD];
    private byte[] encrypted = new byte[128 * 1024];
    private byte[] plain = new byte[128 * 1024];
    private int video, audio, heartbeat;
    private final ByteBuffer lastVideo = ByteBuffer.allocate(4);
    private volatile boolean verified;
    private volatile boolean accepted;
    private volatile boolean started;

    MediaDatagrams(InetAddress local, InetAddress peer) throws IOException, GeneralSecurityException {
        this.peer = peer;
        byte[] secret = new byte[32];
        SecureRandom random = new SecureRandom();
        random.nextBytes(secret);
        random.nextBytes(challenge);
        key = new SecretKeySpec(secret, "AES");
        cipher = Cipher.getInstance("AES/GCM/NoPadding");
        channel = DatagramChannel.open();
        socket = channel.socket();
        try {
            socket.bind(new InetSocketAddress(local, 0));
            socket.setSendBufferSize(256 * 1024);
            socket.setSoTimeout(1600);
        } catch (IOException error) {
            close();
            throw error;
        }
    }

    // This offer only goes through the encrypted direct TCP connection.
    byte[] offer() {
        return ByteBuffer.allocate(67).put((byte) 1).putShort((short) socket.getLocalPort())
                .put(key.getEncoded()).put(challenge).array();
    }

    void verifyPeer() {
        try {
            byte[] input = new byte[17];
            DatagramPacket probe = new DatagramPacket(input, input.length);
            socket.receive(probe);
            if (probe.getLength() != 16 || !peer.equals(probe.getAddress())
                    || !MessageDigest.isEqual(Arrays.copyOf(input, 16), Arrays.copyOf(challenge, 16))) {
                close();
                return;
            }
            channel.connect(probe.getSocketAddress());
            verified = true;
            socket.send(new DatagramPacket(challenge, 16, 16, probe.getSocketAddress()));
        } catch (IOException | RuntimeException failed) {
            close();
        }
    }

    void confirm() {
        if (verified && !socket.isClosed()) accepted = true;
    }

    boolean ready() { return accepted; }
    boolean started() { return started; }
    void start() { started = true; }

    void pulse() throws IOException, GeneralSecurityException {
        lastVideo.putInt(0, video);
        send(CONTROL, lastVideo.array(), 4, null);
    }

    // A missing codec config must not make all subsequent sync frames undecodable.
    void send(int type, byte[] payload, int length, byte[] config) throws IOException, GeneralSecurityException {
        int sequence;
        if (type == VIDEO) sequence = ++video;
        else if (type == AUDIO) sequence = 0x80000000 | ++audio;
        else if (type == CONTROL) sequence = 0x40000000 | ++heartbeat;
        else throw new IOException("Unsupported media");
        if ((sequence & 0x3fffffff) == 0) throw new IOException("Renew media key");
        int extra = config == null ? 0 : 4 + config.length;
        int size = 1 + extra + length;
        if (size > LIMIT - 16 || length < 0 || length > payload.length) throw new IOException("Frame size");
        if (plain.length < size) plain = new byte[size];
        if (encrypted.length < size + 16) encrypted = new byte[size + 16];
        plain[0] = (byte) (config == null ? type : BUNDLE);
        if (config != null) ByteBuffer.wrap(plain).position(1).putInt(config.length).put(config);
        System.arraycopy(payload, 0, plain, 1 + extra, length);
        nonce[8] = (byte) (sequence >>> 24);
        nonce[9] = (byte) (sequence >>> 16);
        nonce[10] = (byte) (sequence >>> 8);
        nonce[11] = (byte) sequence;
        cipher.init(Cipher.ENCRYPT_MODE, key, new GCMParameterSpec(128, nonce));
        int total = cipher.doFinal(plain, 0, size, encrypted, 0);
        wire.putInt(0, 0x4c525501);
        wire.putInt(4, sequence);
        wire.putInt(8, total);
        int count = (total + SHARD - 1) / SHARD;
        for (int base = 0; base < count; base += GROUP) {
            int end = Math.min(base + GROUP, count);
            for (int i = base; i < end; ++i) {
                int offset = i * SHARD;
                emit(i, encrypted, offset, Math.min(SHARD, total - offset));
            }
            if (count <= 1) continue;
            int start = base * SHARD;
            if (total - start >= GROUP * SHARD) {
                // One linear pass over the parity buffer for a complete eight-shard group.
                for (int j = 0; j < SHARD; ++j) {
                    int at = start + j;
                    parity[j] = (byte) (encrypted[at] ^ encrypted[at + SHARD] ^
                            encrypted[at + 2 * SHARD] ^ encrypted[at + 3 * SHARD] ^
                            encrypted[at + 4 * SHARD] ^ encrypted[at + 5 * SHARD] ^
                            encrypted[at + 6 * SHARD] ^ encrypted[at + 7 * SHARD]);
                }
            } else {
                Arrays.fill(parity, (byte) 0);
                for (int i = start; i < total; i += SHARD) {
                    int n = Math.min(SHARD, total - i);
                    for (int j = 0; j < n; ++j) parity[j] ^= encrypted[i + j];
                }
            }
            emit(0x8000 | (base / GROUP), parity, 0, SHARD);
        }
    }

    private void emit(int index, byte[] bytes, int offset, int length) throws IOException {
        wire.clear();
        wire.putShort(12, (short) index);
        wire.position(HEADER);
        wire.put(bytes, offset, length);
        wire.flip();
        if (channel.write(wire) != HEADER + length) throw new IOException("Short datagram");
    }

    @Override public void close() {
        socket.close();
    }
}
