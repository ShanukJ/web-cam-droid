package com.webcamdroid;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.SurfaceTexture;
import android.os.Binder;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.util.Size;

import java.util.List;

/**
 * Foreground service that owns the camera, the frame server and the discovery
 * beacon, so the webcam keeps working when the app is in the background or the
 * screen is off. The activity binds to it for the preview and status.
 *
 * The camera is open only while it is needed: while the app is on screen (for
 * the preview) or while a desktop is connected. Otherwise only the small server
 * and beacon run, waiting for a desktop.
 */
public class StreamService extends Service implements FrameServer.Listener, CameraStreamer.Callback {
    static final String ACTION_STOP = "com.webcamdroid.STOP";
    static final String ACTION_SWITCH = "com.webcamdroid.SWITCH";

    private static final String CHANNEL = "streaming";
    private static final int NOTIFICATION_ID = 1;
    /** Keep the camera open this long after a desktop disconnects, so reconnects are instant. */
    private static final long CAMERA_IDLE_CLOSE_MS = 5000;

    /** Lets the activity know when the service stops (e.g. from the notification). */
    interface StopListener {
        void onServiceStopped();
    }

    final class LocalBinder extends Binder {
        StreamService service() {
            return StreamService.this;
        }
    }

    private final IBinder binder = new LocalBinder();
    private final Handler main = new Handler(Looper.getMainLooper());

    private FrameServer server;
    private Beacon beacon;
    private CameraStreamer camera;
    private PowerManager.WakeLock wakeLock;

    private SurfaceTexture preview;       // non-null while the activity shows the preview
    private volatile String clientAddress;
    private volatile String error;
    private StopListener stopListener;
    private boolean started;

    // ---- lifecycle

    @Override
    public void onCreate() {
        super.onCreate();
        server = new FrameServer(this);
        beacon = new Beacon();
        camera = new CameraStreamer(this, server, this);
        camera.startThreads();
        server.start();
        beacon.start();

        // Keep the CPU awake so streaming and discovery work with the screen off.
        // No WifiLock on purpose: on tested Huawei/EMUI phones a WIFI_MODE_FULL_HIGH_PERF
        // lock made new TCP streams stall for ~28 s (packets lost until TCP backoff),
        // while without it WiFi streaming with the screen off works normally.
        PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "WebCamDroid:stream");
        wakeLock.setReferenceCounted(false);
        wakeLock.acquire();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent != null ? intent.getAction() : null;
        if (ACTION_STOP.equals(action)) {
            stopEverything();
            return START_NOT_STICKY;
        }
        if (ACTION_SWITCH.equals(action)) {
            camera.switchCamera();
            main.postDelayed(this::updateNotification, 1500);
        }
        if (!started) {
            started = true;
            createChannel();
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                startForeground(NOTIFICATION_ID, buildNotification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA);
            } else {
                startForeground(NOTIFICATION_ID, buildNotification());
            }
        }
        // A camera service can't be restarted from the background by the system; the user reopens the app.
        return START_NOT_STICKY;
    }

    @Override
    public IBinder onBind(Intent intent) {
        return binder;
    }

    @Override
    public void onDestroy() {
        main.removeCallbacksAndMessages(null);
        beacon.stop();
        server.stop();
        camera.close();
        camera.stopThreads();
        if (wakeLock != null && wakeLock.isHeld()) wakeLock.release();
        super.onDestroy();
    }

    private void stopEverything() {
        stopForeground(true);
        stopSelf();
        StopListener l = stopListener;
        if (l != null) l.onServiceStopped(); // the activity finishes and unbinds, letting us be destroyed
    }

    // ---- API for the activity (main thread)

    void setStopListener(StopListener l) {
        stopListener = l;
    }

    void stop() {
        stopEverything();
    }

    /** Show the camera preview on this texture, or pass null when the activity goes away. */
    void setPreview(SurfaceTexture texture) {
        preview = texture;
        updateCamera();
    }

    void switchCamera() {
        camera.switchCamera();
        main.postDelayed(this::updateNotification, 1500);
    }

    Size currentSize() {
        return camera.currentSize();
    }

    boolean isFront() {
        return camera.isFront();
    }

    float encodeFps() {
        return camera.encodeFps();
    }

    String clientAddress() {
        return clientAddress;
    }

    String error() {
        return error;
    }

    void clearError() {
        error = null;
    }

    // ---- camera on/off

    private final Runnable closeIfIdle = () -> {
        if (preview == null && !server.hasClient()) camera.close();
    };

    private void updateCamera() {
        main.removeCallbacks(closeIfIdle);
        if (preview != null || server.hasClient()) {
            camera.open(preview);
        } else {
            main.postDelayed(closeIfIdle, CAMERA_IDLE_CLOSE_MS);
        }
    }

    // ---- FrameServer.Listener (server threads)

    @Override
    public int[] onClientRequest(int width, int height, int fps) {
        return camera.request(width, height, fps);
    }

    @Override
    public void onClientConnected(String address) {
        String a = address.startsWith("/") ? address.substring(1) : address;
        clientAddress = a.equals("127.0.0.1") ? "USB (adb)" : a;
        main.post(() -> {
            updateCamera();
            updateNotification();
        });
    }

    @Override
    public void onClientDisconnected() {
        clientAddress = null;
        main.post(() -> {
            updateCamera();
            updateNotification();
        });
    }

    @Override
    public void onSwitchCamera() {
        // Switch requested by the desktop: refresh the notification's camera name too.
        switchCamera();
    }

    // ---- CameraStreamer.Callback (camera thread)

    @Override
    public void onStarted(Size size, boolean front) {
        error = null;
    }

    @Override
    public void onError(String message) {
        error = message;
    }

    // ---- notification

    private void createChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return;
        NotificationChannel ch = new NotificationChannel(CHANNEL, "Webcam", NotificationManager.IMPORTANCE_LOW);
        ch.setDescription("Shown while WebCamDroid is running");
        ch.setShowBadge(false);
        getSystemService(NotificationManager.class).createNotificationChannel(ch);
    }

    private void updateNotification() {
        if (!started) return;
        getSystemService(NotificationManager.class).notify(NOTIFICATION_ID, buildNotification());
    }

    private Notification buildNotification() {
        int immutable = Build.VERSION.SDK_INT >= Build.VERSION_CODES.M ? PendingIntent.FLAG_IMMUTABLE : 0;
        PendingIntent open = PendingIntent.getActivity(this, 0,
                new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
                PendingIntent.FLAG_UPDATE_CURRENT | immutable);
        PendingIntent stop = PendingIntent.getService(this, 1,
                new Intent(this, StreamService.class).setAction(ACTION_STOP), immutable);
        PendingIntent switchCam = PendingIntent.getService(this, 2,
                new Intent(this, StreamService.class).setAction(ACTION_SWITCH), immutable);

        String client = clientAddress;
        String title = client != null ? "Streaming to " + client : "Waiting for desktop";
        List<String> ips = Beacon.localAddresses();
        String text = client != null
                ? (camera.isFront() ? "Front" : "Back") + " camera"
                : "WiFi " + (ips.isEmpty() ? "not connected" : ips.get(0)) + " · or connect USB";

        Notification.Builder b = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL)
                : new Notification.Builder(this);
        b.setSmallIcon(R.drawable.camera_video_24)
                .setContentTitle(title)
                .setContentText(text)
                .setContentIntent(open)
                .setOngoing(true)
                .setShowWhen(false)
                .setCategory(Notification.CATEGORY_SERVICE)
                .addAction(new Notification.Action.Builder(null, "Switch camera", switchCam).build())
                .addAction(new Notification.Action.Builder(null, "Stop", stop).build());
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            b.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE);
        }
        return b.build();
    }
}
