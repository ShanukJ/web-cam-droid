package com.webcamdroid;

import android.Manifest;
import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.graphics.Matrix;
import android.graphics.RectF;
import android.graphics.SurfaceTexture;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Size;
import android.view.Surface;
import android.view.TextureView;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;

/**
 * The visible part of the app: preview, status and buttons. The webcam itself
 * runs in {@link StreamService}, so leaving the app or turning the screen off
 * keeps it working. Use Stop (here or in the notification) to end it.
 */
public class MainActivity extends Activity implements StreamService.StopListener {
    private static final int REQ_PERMISSIONS = 1;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private StreamService service;
    private boolean bound;

    private TextureView preview;
    private TextView status;
    private Button dimButton;

    private boolean dimmed;
    private boolean resumed;
    private Size transformSize;
    private String permissionError;

    private final ServiceConnection connection = new ServiceConnection() {
        @Override
        public void onServiceConnected(ComponentName name, IBinder binder) {
            service = ((StreamService.LocalBinder) binder).service();
            service.setStopListener(MainActivity.this);
            attachPreviewIfReady();
        }

        @Override
        public void onServiceDisconnected(ComponentName name) {
            service = null;
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setContentView(R.layout.activity_main);

        preview = findViewById(R.id.preview);
        status = findViewById(R.id.status);
        dimButton = findViewById(R.id.btn_dim);
        findViewById(R.id.btn_switch).setOnClickListener(v -> { if (service != null) service.switchCamera(); });
        findViewById(R.id.btn_stop).setOnClickListener(v -> {
            if (service != null) service.stop();
            else finish();
        });
        dimButton.setOnClickListener(v -> setDimmed(!dimmed));
        // Tapping anywhere while dimmed restores the screen.
        preview.setOnClickListener(v -> { if (dimmed) setDimmed(false); });

        preview.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture st, int w, int h) {
                attachPreviewIfReady();
            }

            @Override
            public void onSurfaceTextureSizeChanged(SurfaceTexture st, int w, int h) {
                transformSize = null; // recompute
            }

            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture st) {
                if (service != null) service.setPreview(null);
                return true;
            }

            @Override
            public void onSurfaceTextureUpdated(SurfaceTexture st) {
            }
        });

        List<String> missing = new ArrayList<>();
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            missing.add(Manifest.permission.CAMERA);
        }
        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            missing.add(Manifest.permission.POST_NOTIFICATIONS);
        }
        if (missing.isEmpty()) startService();
        else requestPermissions(missing.toArray(new String[0]), REQ_PERMISSIONS);
        refreshStatus();
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        attachPreviewIfReady();
    }

    @Override
    protected void onPause() {
        resumed = false;
        // The service keeps streaming to a connected desktop without the preview.
        if (service != null) service.setPreview(null);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        ui.removeCallbacksAndMessages(null);
        if (bound) {
            if (service != null) service.setStopListener(null);
            unbindService(connection);
            bound = false;
        }
        super.onDestroy();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        if (requestCode != REQ_PERMISSIONS) return;
        if (checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) {
            permissionError = null;
            startService();
        } else {
            permissionError = "Camera permission is required.";
        }
    }

    /** Called by the service when it stops (Stop button or notification action). */
    @Override
    public void onServiceStopped() {
        finish();
    }

    private void startService() {
        Intent i = new Intent(this, StreamService.class);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) startForegroundService(i);
        else startService(i);
        if (!bound) bound = bindService(i, connection, Context.BIND_AUTO_CREATE);
    }

    private void attachPreviewIfReady() {
        if (service != null && resumed && preview.isAvailable()) {
            service.setPreview(preview.getSurfaceTexture());
        }
    }

    private void setDimmed(boolean dim) {
        dimmed = dim;
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.screenBrightness = dim ? 0.01f : WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE;
        getWindow().setAttributes(lp);
        preview.setAlpha(dim ? 0f : 1f);
        status.setVisibility(dim ? View.INVISIBLE : View.VISIBLE);
        dimButton.setText(dim ? "Undim" : "Dim screen");
    }

    /** Rotates and scales the camera buffer so the preview is upright and not stretched. */
    private void updateTransform(Size size) {
        int vw = preview.getWidth(), vh = preview.getHeight();
        if (size == null || vw == 0 || vh == 0) return;
        int rotation = getWindowManager().getDefaultDisplay().getRotation();
        Matrix m = new Matrix();
        RectF view = new RectF(0, 0, vw, vh);
        RectF buffer = new RectF(0, 0, size.getHeight(), size.getWidth());
        float cx = view.centerX(), cy = view.centerY();
        if (rotation == Surface.ROTATION_90 || rotation == Surface.ROTATION_270) {
            buffer.offset(cx - buffer.centerX(), cy - buffer.centerY());
            m.setRectToRect(view, buffer, Matrix.ScaleToFit.FILL);
            float scale = Math.min((float) vh / size.getHeight(), (float) vw / size.getWidth());
            m.postScale(scale, scale, cx, cy);
            m.postRotate(90 * (rotation - 2), cx, cy);
        } else if (rotation == Surface.ROTATION_180) {
            m.postRotate(180, cx, cy);
        }
        preview.setTransform(m);
        transformSize = size;
    }

    private void refreshStatus() {
        StringBuilder sb = new StringBuilder();
        sb.append("WebCamDroid\n");
        List<String> ips = Beacon.localAddresses();
        sb.append("WiFi: ").append(ips.isEmpty() ? "not connected" : String.join(", ", ips))
                .append("  port ").append(FrameServer.PORT).append('\n');
        StreamService s = service;
        if (s != null) {
            Size size = s.currentSize();
            if (size != null && !size.equals(transformSize)) updateTransform(size);
            sb.append("Camera: ").append(s.isFront() ? "front" : "back");
            if (size != null) sb.append("  ").append(size.getWidth()).append('x').append(size.getHeight());
            sb.append('\n');
            String client = s.clientAddress();
            if (client != null) {
                sb.append("Streaming to ").append(client).append(String.format("  %.0f fps", s.encodeFps()));
            } else {
                sb.append("Waiting for desktop…");
            }
            sb.append("\nKeeps running in the background. Tap Stop to end.");
            if (s.error() != null) sb.append("\n").append(s.error());
        } else {
            sb.append("Starting…");
        }
        if (permissionError != null) sb.append("\n").append(permissionError);
        status.setText(sb);
        ui.postDelayed(this::refreshStatus, 1000);
    }
}
