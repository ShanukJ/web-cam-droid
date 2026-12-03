/*
 * Shared memory between the WebCamDroid app (the producer) and the virtual
 * camera DLL (the consumers), plus the pixel helpers both sides need.
 *
 * The app decodes the phone's JPEG frames and writes NV12 (limited range,
 * BT.601) into a named section. Consumers copy the newest frame and scale it
 * to whatever format the video app picked.
 *
 *   Global\  read by the Media Foundation source (Windows 11). It runs inside
 *            the Frame Server service, which creates the section (normal
 *            users may not create Global\ objects); the app opens it.
 *   Local\   read by the DirectShow filter (Windows 10), which runs inside
 *            each video app in the user's session; the app creates it.
 *
 * A sequence counter (odd while the producer writes) lets readers detect torn
 * frames without a lock that a crashed process could leave held.
 */
#ifndef WCD_FRAMEBUF_H
#define WCD_FRAMEBUF_H

#include <windows.h>
#include <stdint.h>
#include <string.h>

#define WCD_SHM_GLOBAL      L"Global\\WebCamDroid.Frames.v1"
#define WCD_SHM_LOCAL       L"Local\\WebCamDroid.Frames.v1"
#define WCD_SHM_MAGIC       0x31444357u /* "WCD1" */
#define WCD_MAX_WIDTH       1920
#define WCD_MAX_HEIGHT      1080
#define WCD_SHM_DATA_OFFSET 64
#define WCD_SHM_SIZE        (WCD_SHM_DATA_OFFSET + WCD_MAX_WIDTH * WCD_MAX_HEIGHT * 3 / 2)
/* Consumers show "no signal" once the producer has been silent this long. */
#define WCD_STALE_MS        1500

/* Frame Server (LocalService) creates the Global\ section; let logged-on users write to it. */
#define WCD_SHM_SDDL L"D:P(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GA;;;IU)S:(ML;;NW;;;ME)"

typedef struct {
    uint32_t magic;
    uint32_t data_offset;
    volatile LONG seq;            /* odd while a frame is being written */
    volatile LONG live;           /* 1: data holds a camera frame; 0: no phone connected */
    uint32_t width, height;       /* NV12 frame in data, stride == width */
    uint32_t fps;                 /* producer's frame rate */
    uint32_t reserved0;
    volatile LONG64 heartbeat_ms; /* GetTickCount64() of the producer's last write */
} wcd_shm_header;

static inline uint8_t *wcd_shm_data(wcd_shm_header *h) { return (uint8_t *)h + WCD_SHM_DATA_OFFSET; }

static inline int wcd_size_ok(uint32_t w, uint32_t h) {
    return w >= 16 && h >= 16 && w <= WCD_MAX_WIDTH && h <= WCD_MAX_HEIGHT && !(w & 1) && !(h & 1);
}

/* ---------- producer ---------- */

static inline void wcd_shm_init(wcd_shm_header *h) {
    if (h->magic == WCD_SHM_MAGIC) return;
    h->data_offset = WCD_SHM_DATA_OFFSET;
    MemoryBarrier();
    h->magic = WCD_SHM_MAGIC;
}

/* Copies an NV12 frame (stride == w) into the section. */
static inline void wcd_shm_write(wcd_shm_header *h, const uint8_t *nv12, uint32_t w, uint32_t hh, uint32_t fps) {
    wcd_shm_init(h);
    InterlockedIncrement(&h->seq);
    h->width = w;
    h->height = hh;
    h->fps = fps;
    memcpy(wcd_shm_data(h), nv12, (size_t)w * hh * 3 / 2);
    InterlockedIncrement(&h->seq);
    InterlockedExchange(&h->live, 1);
    InterlockedExchange64(&h->heartbeat_ms, (LONG64)GetTickCount64());
}

/* Producer is running but has no camera picture (searching, disconnected). */
static inline void wcd_shm_idle(wcd_shm_header *h) {
    wcd_shm_init(h);
    InterlockedExchange(&h->live, 0);
    InterlockedExchange64(&h->heartbeat_ms, (LONG64)GetTickCount64());
}

/* Producer is connected and waiting for the next frame: keep the current picture. */
static inline void wcd_shm_heartbeat(wcd_shm_header *h) {
    InterlockedExchange64(&h->heartbeat_ms, (LONG64)GetTickCount64());
}

/* ---------- consumer ---------- */

/* Readers map the section read-only, so they must use plain (acquire) loads here, never
   interlocked operations, which write even when the value is unchanged. */
/*
 * Copies the newest frame into buf (at least WCD_MAX_WIDTH*WCD_MAX_HEIGHT*3/2
 * bytes) if it changed since *last_seq. Returns 1 if buf now holds a live
 * frame (new or the previous one), 0 if consumers should show "no signal".
 */
static inline int wcd_shm_read(wcd_shm_header *h, LONG *last_seq, uint8_t *buf, uint32_t *w, uint32_t *hh) {
    if (!h || h->magic != WCD_SHM_MAGIC) return 0;
    LONG64 beat = ReadAcquire64(&h->heartbeat_ms);
    if (!ReadAcquire(&h->live) || (LONG64)GetTickCount64() - beat > WCD_STALE_MS) return 0;
    LONG s = ReadAcquire(&h->seq);
    if (s == *last_seq) return *w != 0;
    if (s & 1) return *w != 0;                       /* mid-write: keep the previous frame */
    uint32_t fw = h->width, fh = h->height;
    if (!wcd_size_ok(fw, fh)) return 0;
    memcpy(buf, wcd_shm_data(h), (size_t)fw * fh * 3 / 2);
    MemoryBarrier();
    if (ReadAcquire(&h->seq) != s) return *w != 0; /* torn: retry next time */
    *last_seq = s;
    *w = fw;
    *hh = fh;
    return 1;
}

/* ---------- pixels ---------- */

/*
 * Source rectangle (in source pixels) that fills dw x dh with the same aspect
 * ratio, cropping the longer side evenly. Keeps the picture undistorted when a
 * video app picks a different shape than the producer sends.
 */
static inline void wcd_crop_rect(int sw, int sh, int dw, int dh, int *x0, int *y0, int *cw, int *ch) {
    if ((int64_t)sw * dh > (int64_t)sh * dw) {          /* source wider: crop left/right */
        *ch = sh;
        *cw = (int)((int64_t)sh * dw / dh) & ~1;
    } else {
        *cw = sw;
        *ch = (int)((int64_t)sw * dh / dw) & ~1;
    }
    if (*cw < 2) *cw = 2;
    if (*ch < 2) *ch = 2;
    *x0 = ((sw - *cw) / 2) & ~1;
    *y0 = ((sh - *ch) / 2) & ~1;
}

/* NV12 (stride == sw) -> NV12 with its own strides, scaled with nearest neighbour. */
static inline void wcd_nv12_to_nv12(const uint8_t *src, int sw, int sh,
                                    uint8_t *dy, int ystride, uint8_t *duv, int uvstride, int dw, int dh) {
    int x0, y0, cw, ch;
    wcd_crop_rect(sw, sh, dw, dh, &x0, &y0, &cw, &ch);
    const uint8_t *suv = src + (size_t)sw * sh;
    if (cw == dw && ch == dh) {
        for (int y = 0; y < dh; y++) memcpy(dy + (size_t)y * ystride, src + (size_t)(y0 + y) * sw + x0, (size_t)dw);
        for (int y = 0; y < dh / 2; y++)
            memcpy(duv + (size_t)y * uvstride, suv + (size_t)(y0 / 2 + y) * sw + x0, (size_t)dw);
        return;
    }
    for (int y = 0; y < dh; y++) {
        const uint8_t *row = src + (size_t)(y0 + (int64_t)y * ch / dh) * sw + x0;
        uint8_t *o = dy + (size_t)y * ystride;
        for (int x = 0; x < dw; x++) o[x] = row[(int64_t)x * cw / dw];
    }
    for (int y = 0; y < dh / 2; y++) {
        const uint8_t *row = suv + (size_t)(y0 / 2 + (int64_t)y * (ch / 2) / (dh / 2)) * sw + x0;
        uint8_t *o = duv + (size_t)y * uvstride;
        for (int x = 0; x < dw / 2; x++) {
            int sx = (int)((int64_t)x * (cw / 2) / (dw / 2)) * 2;
            o[2 * x] = row[sx];
            o[2 * x + 1] = row[sx + 1];
        }
    }
}

/* NV12 (stride == sw) -> YUY2, scaled with nearest neighbour. */
static inline void wcd_nv12_to_yuy2(const uint8_t *src, int sw, int sh, uint8_t *dst, int stride, int dw, int dh) {
    int x0, y0, cw, ch;
    wcd_crop_rect(sw, sh, dw, dh, &x0, &y0, &cw, &ch);
    const uint8_t *suv = src + (size_t)sw * sh;
    for (int y = 0; y < dh; y++) {
        int sy = y0 + (int)((int64_t)y * ch / dh);
        const uint8_t *yr = src + (size_t)sy * sw + x0;
        const uint8_t *cr = suv + (size_t)(sy / 2) * sw + (x0 & ~1);
        uint8_t *o = dst + (size_t)y * stride;
        for (int x = 0; x < dw; x += 2) {
            int sx0 = (int)((int64_t)x * cw / dw), sx1 = (int)((int64_t)(x + 1) * cw / dw);
            const uint8_t *c = cr + (sx0 & ~1);
            o[0] = yr[sx0];
            o[1] = c[0];
            o[2] = yr[sx1];
            o[3] = c[1];
            o += 4;
        }
    }
}

/* "No signal": dark grey with a slowly moving bar, so apps can tell the feed is alive. */
static inline uint8_t wcd_placeholder_luma(int y, int h, double t) {
    int bar = (int)(t * 40) % (h + 40) - 40;
    return (y >= bar && y < bar + 40) ? 60 : 40;
}

static inline void wcd_placeholder_nv12(uint8_t *dy, int ystride, uint8_t *duv, int uvstride, int w, int h, double t) {
    for (int y = 0; y < h; y++) memset(dy + (size_t)y * ystride, wcd_placeholder_luma(y, h, t), (size_t)w);
    for (int y = 0; y < h / 2; y++) memset(duv + (size_t)y * uvstride, 128, (size_t)w);
}

static inline void wcd_placeholder_yuy2(uint8_t *dst, int stride, int w, int h, double t) {
    for (int y = 0; y < h; y++) {
        uint8_t yv = wcd_placeholder_luma(y, h, t), *o = dst + (size_t)y * stride;
        for (int x = 0; x < w; x += 2) { o[0] = yv; o[1] = 128; o[2] = yv; o[3] = 128; o += 4; }
    }
}

static inline double wcd_now_s(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

#endif
