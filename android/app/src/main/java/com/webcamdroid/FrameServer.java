package com.webcamdroid;

import android.util.Log;

import java.io.BufferedOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;

/**
 * TCP server that streams JPEG frames to one desktop client at a time.
 * See PROTOCOL.md in the repository root for the wire format.
 *
 * Only the newest frame is kept: if the network is slower than the camera,
 * older frames are dropped instead of queued, so latency stays low.
 */
final class FrameServer {
    private static final String TAG = "FrameServer";

    static final int PORT = 8765;
    static final int PROTOCOL_VERSION = 1;

    interface Listener {
        /** A client asked for a frame size. Returns the size actually used as {width, height}. */
        int[] onClientRequest(int width, int height, int fps);

        void onClientConnected(String address);

        void onClientDisconnected();

        /** The desktop asked to switch between front and back camera. */
        void onSwitchCamera();
    }

    private final Listener listener;
    private final Object frameLock = new Object();
    private byte[] latestFrame;
    private int latestWidth, latestHeight;
    private long latestTimestampUs;
    private long frameSeq;

    private volatile boolean running;
    private volatile Socket currentClient;
    private volatile long framesSent;
    private ServerSocket serverSocket;
    private Thread acceptThread;

    FrameServer(Listener listener) {
        this.listener = listener;
    }

    boolean hasClient() {
        return currentClient != null;
    }

    long framesSent() {
        return framesSent;
    }

    void start() {
        if (running) return;
        running = true;
        acceptThread = new Thread(this::acceptLoop, "wcd-accept");
        acceptThread.start();
    }

    /**
     * Stops the server. A connected desktop is first sent a zero-length frame, meaning
     * "stopped on the phone on purpose", so it doesn't relaunch the app (see PROTOCOL.md).
     */
    void stop() {
        running = false;
        closeQuietly(serverSocket);
        synchronized (frameLock) {
            frameLock.notifyAll();
        }
        // Give the sender thread a moment to send the stop marker (it never interleaves with a frame).
        long deadline = android.os.SystemClock.uptimeMillis() + 500;
        while (currentClient != null && android.os.SystemClock.uptimeMillis() < deadline) {
            try {
                Thread.sleep(20);
            } catch (InterruptedException e) {
                break;
            }
        }
        closeQuietly(currentClient);
    }

    /** Publish a new encoded JPEG frame. The array must not be modified afterwards. */
    void offerFrame(byte[] jpeg, int width, int height, long timestampUs) {
        synchronized (frameLock) {
            latestFrame = jpeg;
            latestWidth = width;
            latestHeight = height;
            latestTimestampUs = timestampUs;
            frameSeq++;
            frameLock.notifyAll();
        }
    }

    private void acceptLoop() {
        try {
            serverSocket = new ServerSocket();
            serverSocket.setReuseAddress(true);
            serverSocket.bind(new InetSocketAddress(PORT));
            while (running) {
                Socket s = serverSocket.accept();
                // A new client replaces the old one, so a desktop that reconnects
                // after a crash or cable pull never sees "busy".
                Socket old = currentClient;
                if (old != null) closeQuietly(old);
                Thread t = new Thread(() -> serveClient(s), "wcd-client");
                t.start();
            }
        } catch (IOException e) {
            if (running) Log.e(TAG, "server error", e);
        }
    }

    private void serveClient(Socket s) {
        currentClient = s;
        String addr = String.valueOf(s.getInetAddress());
        try {
            s.setTcpNoDelay(true);
            s.setSendBufferSize(512 * 1024);

            // Hello line from client: "WCD <version> <width> <height> <fps>\n" (optional).
            int reqW = 1280, reqH = 720, reqFps = 30;
            s.setSoTimeout(2000);
            try {
                String hello = readLine(s.getInputStream());
                String[] p = hello.trim().split("\\s+");
                if (p.length >= 5 && p[0].equals("WCD")) {
                    reqW = Integer.parseInt(p[2]);
                    reqH = Integer.parseInt(p[3]);
                    reqFps = Integer.parseInt(p[4]);
                }
            } catch (SocketTimeoutException | NumberFormatException ignored) {
                // Keep defaults.
            }
            s.setSoTimeout(0);

            int[] size = listener.onClientRequest(reqW, reqH, reqFps);
            listener.onClientConnected(addr);
            synchronized (frameLock) {
                latestFrame = null; // never start with a frame from before this request
            }
            // While the camera restarts for the requested size, frames of the old
            // size can still arrive; skip them for a moment. After that any size
            // is sent (e.g. the user switched to a camera without this size).
            long settleUntil = System.currentTimeMillis() + 3000;

            OutputStream raw = s.getOutputStream();
            raw.write(("OK " + PROTOCOL_VERSION + " " + size[0] + " " + size[1] + "\n")
                    .getBytes(StandardCharsets.US_ASCII));
            raw.flush();

            // Commands from the desktop, one per line (e.g. "SWITCH"). Unknown ones are ignored.
            InputStream in = s.getInputStream();
            Thread reader = new Thread(() -> {
                try {
                    while (currentClient == s) {
                        String cmd = readLine(in).trim();
                        if (cmd.equals("SWITCH")) listener.onSwitchCamera();
                    }
                } catch (IOException ignored) {
                }
            }, "wcd-commands");
            reader.setDaemon(true);
            reader.start();

            DataOutputStream out = new DataOutputStream(new BufferedOutputStream(raw, 256 * 1024));
            long lastSeq = -1;
            while (running && currentClient == s) {
                byte[] frame;
                int fw, fh;
                long ts;
                synchronized (frameLock) {
                    while (running && currentClient == s && frameSeq == lastSeq) {
                        frameLock.wait(500);
                    }
                    if (!running || currentClient != s) break;
                    frame = latestFrame;
                    fw = latestWidth;
                    fh = latestHeight;
                    ts = latestTimestampUs;
                    lastSeq = frameSeq;
                }
                if (frame == null) continue;
                if ((fw != size[0] || fh != size[1]) && System.currentTimeMillis() < settleUntil) continue;
                out.writeInt(frame.length);
                out.writeLong(ts);
                out.write(frame);
                out.flush();
                framesSent++;
            }
            if (!running) {
                out.writeInt(0); // stop marker: zero-length frame
                out.writeLong(0);
                out.flush();
            }
        } catch (IOException | InterruptedException e) {
            Log.i(TAG, "client " + addr + " gone: " + e.getMessage());
        } finally {
            closeQuietly(s);
            if (currentClient == s) {
                currentClient = null;
                listener.onClientDisconnected();
            }
        }
    }

    private static String readLine(InputStream in) throws IOException {
        StringBuilder sb = new StringBuilder();
        int c;
        while ((c = in.read()) != -1 && c != '\n') {
            sb.append((char) c);
            if (sb.length() > 256) break;
        }
        if (c == -1 && sb.length() == 0) throw new java.io.EOFException();
        return sb.toString();
    }

    private static void closeQuietly(java.io.Closeable c) {
        if (c == null) return;
        try {
            c.close();
        } catch (IOException ignored) {
        }
    }
}
