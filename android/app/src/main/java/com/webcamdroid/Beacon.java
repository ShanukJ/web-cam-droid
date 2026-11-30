package com.webcamdroid;

import android.os.Build;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * Broadcasts a small UDP packet once per second so desktop clients on the same
 * WiFi network can find the phone without typing an IP address.
 *
 * Payload: "WEBCAMDROID <protocol> <tcp-port> <device-name>"
 */
final class Beacon {
    static final int PORT = 8766;

    private volatile boolean running;
    private Thread thread;

    void start() {
        if (running) return;
        running = true;
        thread = new Thread(this::loop, "wcd-beacon");
        thread.start();
    }

    void stop() {
        running = false;
        if (thread != null) thread.interrupt();
    }

    private void loop() {
        String name = (Build.MANUFACTURER + " " + Build.MODEL).replace(' ', '_');
        byte[] payload = ("WEBCAMDROID " + FrameServer.PROTOCOL_VERSION + " " + FrameServer.PORT + " " + name)
                .getBytes(StandardCharsets.US_ASCII);
        try (DatagramSocket socket = new DatagramSocket()) {
            socket.setBroadcast(true);
            while (running) {
                for (InetAddress dst : broadcastAddresses()) {
                    try {
                        socket.send(new DatagramPacket(payload, payload.length, dst, PORT));
                    } catch (Exception ignored) {
                        // Network may be down; try again next second.
                    }
                }
                Thread.sleep(1000);
            }
        } catch (Exception ignored) {
        }
    }

    private static List<InetAddress> broadcastAddresses() {
        List<InetAddress> out = new ArrayList<>();
        try {
            for (NetworkInterface ni : Collections.list(NetworkInterface.getNetworkInterfaces())) {
                if (!ni.isUp() || ni.isLoopback()) continue;
                for (InterfaceAddress ia : ni.getInterfaceAddresses()) {
                    InetAddress b = ia.getBroadcast();
                    if (b != null) out.add(b);
                }
            }
        } catch (Exception ignored) {
        }
        if (out.isEmpty()) {
            try {
                out.add(InetAddress.getByName("255.255.255.255"));
            } catch (Exception ignored) {
            }
        }
        return out;
    }

    /** Local IPv4 addresses, for display in the UI. */
    static List<String> localAddresses() {
        List<String> out = new ArrayList<>();
        try {
            for (NetworkInterface ni : Collections.list(NetworkInterface.getNetworkInterfaces())) {
                if (!ni.isUp() || ni.isLoopback()) continue;
                for (InetAddress a : Collections.list(ni.getInetAddresses())) {
                    if (a instanceof java.net.Inet4Address) out.add(a.getHostAddress());
                }
            }
        } catch (Exception ignored) {
        }
        return out;
    }
}
