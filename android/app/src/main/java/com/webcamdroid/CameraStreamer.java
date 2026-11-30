package com.webcamdroid;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.ImageFormat;
import android.graphics.Rect;
import android.graphics.SurfaceTexture;
import android.graphics.YuvImage;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Log;
import android.util.Range;
import android.util.Size;
import android.view.Surface;

import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Opens a camera with Camera2, shows a preview and encodes frames to JPEG
 * (only while a desktop client is connected) for {@link FrameServer}.
 */
final class CameraStreamer {
    private static final String TAG = "CameraStreamer";
    private static final int JPEG_QUALITY = 80;

    interface Callback {
        /** Called on the camera thread after the camera (re)starts with this size. */
        void onStarted(Size size, boolean front);

        void onError(String message);
    }

    private final CameraManager manager;
    private final FrameServer server;
    private final Callback callback;

    private HandlerThread cameraThread, encoderThread;
    private Handler cameraHandler, encoderHandler;

    private CameraDevice device;
    private CameraCaptureSession session;
    private ImageReader reader;
    private SurfaceTexture previewTexture;
    private Surface previewSurface;

    private boolean useFront;
    private int wantWidth = 1280, wantHeight = 720, wantFps = 30;
    private volatile Size currentSize;
    private boolean open;
    private int generation; // bumped on every restart; stale camera callbacks are ignored

    // Encoder scratch buffers, reused between frames (encoder thread only).
    private byte[] nv21, uRow, vRow;
    private final ByteArrayOutputStream jpegOut = new ByteArrayOutputStream(256 * 1024);
    private volatile float encodeFps;
    private long fpsWindowStart;
    private int fpsWindowFrames;

    CameraStreamer(Context context, FrameServer server, Callback callback) {
        this.manager = (CameraManager) context.getSystemService(Context.CAMERA_SERVICE);
        this.server = server;
        this.callback = callback;
    }

    float encodeFps() {
        return encodeFps;
    }

    Size currentSize() {
        return currentSize;
    }

    boolean isFront() {
        return useFront;
    }

    void startThreads() {
        cameraThread = new HandlerThread("wcd-camera");
        cameraThread.start();
        cameraHandler = new Handler(cameraThread.getLooper());
        encoderThread = new HandlerThread("wcd-encoder");
        encoderThread.start();
        encoderHandler = new Handler(encoderThread.getLooper());
    }

    void stopThreads() {
        cameraThread.quitSafely();
        encoderThread.quitSafely();
    }

    /** Start (or restart) the camera. previewTexture may be null. */
    void open(SurfaceTexture previewTexture) {
        cameraHandler.post(() -> {
            // onResume and the preview-surface callback can both ask; open only once.
            if (open && this.previewTexture == previewTexture && currentSize != null) return;
            this.previewTexture = previewTexture;
            open = true;
            restartLocked();
        });
    }

    void close() {
        cameraHandler.post(() -> {
            open = false;
            closeLocked();
        });
    }

    void switchCamera() {
        cameraHandler.post(() -> {
            useFront = !useFront;
            if (open) restartLocked();
        });
    }

    /**
     * Called from the server thread when a client asks for a size.
     * Returns the size that will be streamed and restarts the camera if needed.
     */
    int[] request(int width, int height, int fps) {
        Size chosen;
        try {
            chosen = chooseSize(cameraId(useFront), width, height);
        } catch (Exception e) {
            chosen = new Size(width, height);
        }
        final Size target = chosen;
        cameraHandler.post(() -> {
            boolean changed = wantWidth != width || wantHeight != height || wantFps != fps;
            wantWidth = width;
            wantHeight = height;
            wantFps = fps;
            if (open && (changed || currentSize == null || !currentSize.equals(target))) restartLocked();
        });
        return new int[]{target.getWidth(), target.getHeight()};
    }

    // ---- camera thread ----

    private void closeLocked() {
        generation++;
        if (session != null) {
            session.close();
            session = null;
        }
        if (device != null) {
            device.close();
            device = null;
        }
        if (reader != null) {
            reader.close();
            reader = null;
        }
        if (previewSurface != null) {
            previewSurface.release();
            previewSurface = null;
        }
        currentSize = null;
    }

    @SuppressLint("MissingPermission")
    private void restartLocked() {
        closeLocked();
        try {
            String id = cameraId(useFront);
            Size size = chooseSize(id, wantWidth, wantHeight);
            currentSize = size;

            reader = ImageReader.newInstance(size.getWidth(), size.getHeight(), ImageFormat.YUV_420_888, 3);
            reader.setOnImageAvailableListener(this::onImage, encoderHandler);

            final int gen = generation;
            manager.openCamera(id, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice cam) {
                    if (gen != generation || !open) {
                        cam.close(); // superseded by a newer restart or close
                        return;
                    }
                    device = cam;
                    createSession(id, size);
                }

                @Override
                public void onDisconnected(CameraDevice cam) {
                    cam.close();
                    if (device == cam) device = null;
                }

                @Override
                public void onError(CameraDevice cam, int error) {
                    cam.close();
                    if (device == cam) {
                        device = null;
                        callback.onError("Camera error " + error + " (in use by another app?)");
                    }
                }
            }, cameraHandler);
        } catch (Exception e) {
            Log.e(TAG, "open failed", e);
            callback.onError("Cannot open camera: " + e.getMessage());
        }
    }

    private void createSession(String id, Size size) {
        try {
            List<Surface> targets = new ArrayList<>();
            targets.add(reader.getSurface());
            if (previewTexture != null) {
                previewTexture.setDefaultBufferSize(size.getWidth(), size.getHeight());
                previewSurface = new Surface(previewTexture);
                targets.add(previewSurface);
            }
            final CameraDevice cam = device;
            cam.createCaptureSession(targets, new CameraCaptureSession.StateCallback() {
                @Override
                public void onConfigured(CameraCaptureSession s) {
                    if (device != cam) {
                        s.close();
                        return;
                    }
                    session = s;
                    try {
                        CaptureRequest.Builder b = cam.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);
                        for (Surface t : targets) b.addTarget(t);
                        b.set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO);
                        b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO);
                        Range<Integer> fps = chooseFps(id, wantFps);
                        if (fps != null) b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, fps);
                        s.setRepeatingRequest(b.build(), null, cameraHandler);
                        callback.onStarted(size, useFront);
                    } catch (Exception e) {
                        callback.onError("Cannot start capture: " + e.getMessage());
                    }
                }

                @Override
                public void onConfigureFailed(CameraCaptureSession s) {
                    callback.onError("Camera session configuration failed");
                }
            }, cameraHandler);
        } catch (Exception e) {
            callback.onError("Cannot create session: " + e.getMessage());
        }
    }

    private String cameraId(boolean front) throws CameraAccessException {
        String fallback = null;
        int want = front ? CameraCharacteristics.LENS_FACING_FRONT : CameraCharacteristics.LENS_FACING_BACK;
        for (String id : manager.getCameraIdList()) {
            Integer facing = manager.getCameraCharacteristics(id).get(CameraCharacteristics.LENS_FACING);
            if (facing != null && facing == want) return id;
            if (fallback == null) fallback = id;
        }
        if (fallback == null) throw new CameraAccessException(CameraAccessException.CAMERA_ERROR, "no camera");
        return fallback;
    }

    /** Exact size if supported, else the closest size with the same aspect ratio, else the closest area. */
    private Size chooseSize(String id, int w, int h) throws CameraAccessException {
        StreamConfigurationMap map = manager.getCameraCharacteristics(id)
                .get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        Size[] sizes = map.getOutputSizes(ImageFormat.YUV_420_888);
        Size best = null;
        long bestScore = Long.MAX_VALUE;
        long wantArea = (long) w * h;
        for (Size s : sizes) {
            if (s.getWidth() == w && s.getHeight() == h) return s;
            boolean sameAspect = (long) s.getWidth() * h == (long) s.getHeight() * w;
            long score = Math.abs((long) s.getWidth() * s.getHeight() - wantArea) + (sameAspect ? 0 : (1L << 40));
            if (score < bestScore) {
                bestScore = score;
                best = s;
            }
        }
        return best;
    }

    /** Prefer a range whose max is the target fps with the lowest min (better in low light). */
    private Range<Integer> chooseFps(String id, int fps) throws CameraAccessException {
        Range<Integer>[] ranges = manager.getCameraCharacteristics(id)
                .get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES);
        if (ranges == null || ranges.length == 0) return null;
        Range<Integer> best = null;
        for (Range<Integer> r : ranges) {
            if (r.getUpper() != fps) continue;
            if (best == null || r.getLower() < best.getLower()) best = r;
        }
        if (best != null) return best;
        // Otherwise the highest range not above the target.
        Arrays.sort(ranges, (a, b) -> a.getUpper() - b.getUpper());
        for (Range<Integer> r : ranges) if (r.getUpper() <= fps) best = r;
        return best != null ? best : ranges[0];
    }

    // ---- encoder thread ----

    private void onImage(ImageReader r) {
        Image img;
        try {
            img = r.acquireLatestImage();
        } catch (IllegalStateException e) {
            return;
        }
        if (img == null) return;
        try {
            if (!server.hasClient()) return;
            int w = img.getWidth(), h = img.getHeight();
            toNv21(img);
            jpegOut.reset();
            new YuvImage(nv21, ImageFormat.NV21, w, h, null).compressToJpeg(new Rect(0, 0, w, h), JPEG_QUALITY, jpegOut);
            server.offerFrame(jpegOut.toByteArray(), w, h, img.getTimestamp() / 1000);
            countFps();
        } catch (Exception e) {
            Log.w(TAG, "encode failed", e);
            callback.onError("Encode failed: " + e);
        } finally {
            img.close();
        }
    }

    private void countFps() {
        long now = SystemClock.elapsedRealtime();
        if (fpsWindowStart == 0) fpsWindowStart = now;
        fpsWindowFrames++;
        if (now - fpsWindowStart >= 1000) {
            encodeFps = fpsWindowFrames * 1000f / (now - fpsWindowStart);
            fpsWindowFrames = 0;
            fpsWindowStart = now;
        }
    }

    /** Converts YUV_420_888 to NV21 (Y plane followed by interleaved V,U). */
    private void toNv21(Image img) {
        int w = img.getWidth(), h = img.getHeight();
        int ySize = w * h;
        int need = ySize + ySize / 2;
        if (nv21 == null || nv21.length != need) nv21 = new byte[need];

        Image.Plane[] planes = img.getPlanes();
        // Y
        ByteBuffer yBuf = planes[0].getBuffer();
        int yRowStride = planes[0].getRowStride();
        if (yRowStride == w) {
            yBuf.get(nv21, 0, ySize);
        } else {
            for (int row = 0; row < h; row++) {
                yBuf.position(row * yRowStride);
                yBuf.get(nv21, row * w, w);
            }
        }

        ByteBuffer uBuf = planes[1].getBuffer();
        ByteBuffer vBuf = planes[2].getBuffer();
        int uvRowStride = planes[1].getRowStride();
        int uvPixelStride = planes[1].getPixelStride();
        int vRowStride = planes[2].getRowStride();
        int cw = w / 2, ch = h / 2;
        int rowBytes = (cw - 1) * uvPixelStride + 1;
        if (uRow == null || uRow.length < rowBytes) {
            uRow = new byte[rowBytes];
            vRow = new byte[rowBytes];
        }
        // Bulk-copy each chroma row, then interleave as V,U. Works for any plane layout.
        int pos = ySize;
        for (int row = 0; row < ch; row++) {
            uBuf.position(row * uvRowStride);
            uBuf.get(uRow, 0, rowBytes);
            vBuf.position(row * vRowStride);
            vBuf.get(vRow, 0, rowBytes);
            for (int i = 0; i < rowBytes; i += uvPixelStride) {
                nv21[pos++] = vRow[i];
                nv21[pos++] = uRow[i];
            }
        }
    }
}
