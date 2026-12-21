package org.xrealboosteroid;

import android.util.Log;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketAddress;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

/**
 * Local phone bridge for the glasses' native xreal-boosteroid binary:
 * - TCP :27196 -> serves Boosteroid auth tokens + selected game & stream settings (/sync, /launch).
 * - UDP :27195 -> receives "XPADHELLO" from the glasses (through xbulk tunnel) and streams
 *   21-byte XPAD Bluetooth/USB gamepad packets back to the glasses with sub-ms latency.
 */
final class GlassesBridge implements AutoCloseable {
    static final int TCP_PORT = 27196;
    static final int UDP_PORT = 27195;
    private static final String TAG = "XrealBoosteroidBridge";

    interface PayloadProvider {
        String buildSyncJson(boolean isLaunch);
    }

    private final PayloadProvider provider;
    private final Object sendLock = new Object();
    private final byte[] pendingPad = new byte[21];
    private boolean padDirty;
    private ServerSocket tcpServer;
    private DatagramSocket udpSocket;
    private Thread tcpThread, udpThread, sendThread;
    private volatile boolean closed;
    private volatile SocketAddress glassesUdpPeer;
    private volatile long lastPeerMs;
    private volatile long lastSyncMs;
    private volatile long packetsSent;

    GlassesBridge(PayloadProvider provider) {
        this.provider = provider;
    }

    void start() throws IOException {
        tcpServer = new ServerSocket();
        tcpServer.setReuseAddress(true);
        tcpServer.bind(new InetSocketAddress(TCP_PORT));
        tcpThread = new Thread(this::tcpLoop, "bstr-bridge-tcp");
        tcpThread.setDaemon(true);
        tcpThread.start();

        udpSocket = new DatagramSocket(null);
        udpSocket.setReuseAddress(true);
        udpSocket.bind(new InetSocketAddress(UDP_PORT));
        udpThread = new Thread(this::udpLoop, "bstr-bridge-udp");
        udpThread.setDaemon(true);
        udpThread.start();

        sendThread = new Thread(this::sendLoop, "bstr-bridge-send");
        sendThread.setDaemon(true);
        sendThread.start();
        Log.i(TAG, "Bridge listening TCP :" + TCP_PORT + " UDP :" + UDP_PORT);
    }

    boolean isGlassesGamepadLinked() {
        return glassesUdpPeer != null && (System.currentTimeMillis() - lastPeerMs) < 6000L;
    }

    long lastSyncMs() { return lastSyncMs; }
    long packetsSent() { return packetsSent; }

    void sendGamepad(int buttonsMask, int lx, int ly, int rx, int ry, int l2, int r2, int hat) {
        if (closed || glassesUdpPeer == null) return;
        synchronized (sendLock) {
            ByteBuffer b = ByteBuffer.wrap(pendingPad).order(ByteOrder.LITTLE_ENDIAN);
            b.put((byte) 'X').put((byte) 'P').put((byte) 'A').put((byte) 'D');
            b.putInt(buttonsMask);
            b.putShort((short) lx).putShort((short) ly);
            b.putShort((short) rx).putShort((short) ry);
            b.putShort((short) l2).putShort((short) r2);
            b.put((byte) (hat & 0x0f));
            padDirty = true;
            sendLock.notify();
        }
    }

    private void sendLoop() {
        byte[] pkt = new byte[21];
        while (!closed) {
            synchronized (sendLock) {
                while (!closed && !padDirty) {
                    try { sendLock.wait(500); } catch (InterruptedException e) { return; }
                }
                if (closed) return;
                System.arraycopy(pendingPad, 0, pkt, 0, pkt.length);
                padDirty = false;
            }
            SocketAddress peer = glassesUdpPeer;
            DatagramSocket sock = udpSocket;
            if (peer == null || sock == null) continue;
            try {
                sock.send(new DatagramPacket(pkt, pkt.length, peer));
                packetsSent++;
            } catch (IOException ignored) {}
        }
    }

    private void tcpLoop() {
        while (!closed) {
            try (Socket c = tcpServer.accept()) {
                c.setSoTimeout(3000);
                BufferedReader in = new BufferedReader(new InputStreamReader(c.getInputStream(), StandardCharsets.US_ASCII));
                String line = in.readLine();
                if (line == null) continue;
                boolean isLaunch = line.contains(" /launch");
                String h;
                while ((h = in.readLine()) != null && !h.isEmpty()) {}

                String json = provider.buildSyncJson(isLaunch);
                lastSyncMs = System.currentTimeMillis();
                byte[] body = json.getBytes(StandardCharsets.UTF_8);
                String hdr = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                        + body.length + "\r\nConnection: close\r\n\r\n";
                OutputStream os = c.getOutputStream();
                os.write(hdr.getBytes(StandardCharsets.US_ASCII));
                os.write(body);
                os.flush();
            } catch (IOException ignored) {}
        }
    }

    private void udpLoop() {
        byte[] buf = new byte[64];
        DatagramPacket pkt = new DatagramPacket(buf, buf.length);
        while (!closed) {
            try {
                pkt.setLength(buf.length);
                udpSocket.receive(pkt);
                if (pkt.getLength() >= 4 && buf[0] == 'X' && buf[1] == 'P' && buf[2] == 'A' && buf[3] == 'D') {
                    glassesUdpPeer = pkt.getSocketAddress();
                    lastPeerMs = System.currentTimeMillis();
                }
            } catch (IOException ignored) {}
        }
    }

    @Override
    public void close() {
        closed = true;
        synchronized (sendLock) { sendLock.notifyAll(); }
        if (tcpServer != null) try { tcpServer.close(); } catch (IOException ignored) {}
        if (udpSocket != null) udpSocket.close();
    }
}
