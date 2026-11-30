/*
 * webcamdroid - use an Android phone running the WebCamDroid app as a webcam.
 *
 * Receives JPEG frames from the phone (USB via adb, or WiFi), decodes them
 * and writes YUYV frames into a v4l2loopback device, which every Linux video
 * app (Zoom, Meet in Chrome/Firefox, OBS, Teams, ...) sees as a normal camera.
 *
 * No libraries beyond libc. See ../PROTOCOL.md for the wire format.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "jpeg.h"

#define VERSION        "1.0.0"
#define DEFAULT_PORT   8765
#define BEACON_PORT    8766
#define APP_ACTIVITY   "com.webcamdroid/.MainActivity"
#define MAX_FRAME      (16 * 1024 * 1024)

enum mode { MODE_AUTO, MODE_USB, MODE_WIFI };

static struct {
    enum mode mode;
    const char *host;       /* WiFi: fixed phone IP, or NULL to discover */
    int port;
    const char *device;     /* v4l2loopback device, NULL = auto-detect */
    int width, height, fps;
    int rotate180, mirror;
    const char *snapshot;   /* write one frame as PPM and exit */
    int verbose;
    int ui;                 /* driven by the GUI: machine-readable stdout, commands on stdin */
} opt = { MODE_AUTO, NULL, DEFAULT_PORT, NULL, 1280, 720, 30, 0, 0, NULL, 0, 0 };

static volatile sig_atomic_t g_stop;
static int g_pending_switch;   /* GUI asked to switch the phone camera */
static int g_phone_stopped;    /* user pressed Stop on the phone: don't relaunch the app */

/* ---------- small utilities ---------- */

static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

/*
 * UI protocol (only with --ui), one message per line on stdout:
 *   LOG <text> | STATE <searching|waiting-usb|waiting-ip|connected|disconnected> [detail]
 *   STATS <fps> <mbit/s> <width> <height> | ERROR <nodevice|device> <text>
 *   PREVIEW <w> <h>  followed by w*h*3 bytes of RGB
 * stdin lines: SWITCH | MIRROR <0|1> | ROTATE <0|1>; EOF (GUI closed) stops the program.
 */
static void ui_msg(const char *fmt, ...) {
    if (!opt.ui) return;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    if (write_all(1, line, (size_t)n)) g_stop = 1; /* GUI is gone */
}

static void logmsg(const char *fmt, ...) {
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (opt.ui) {
        ui_msg("LOG %s", msg);
        return;
    }
    char ts[16];
    time_t t = time(NULL);
    strftime(ts, sizeof ts, "%H:%M:%S", localtime(&t));
    fprintf(stderr, "\r\033[K[%s] %s\n", ts, msg);
}

/* Sends a STATE message only when the state changes. */
static void ui_state(const char *state) {
    static char last[64];
    if (!strcmp(last, state)) return;
    snprintf(last, sizeof last, "%s", state);
    ui_msg("STATE %s", state);
}

/* Reads GUI commands from stdin without blocking. */
static void ui_poll(void) {
    if (!opt.ui) return;
    static char buf[256];
    static size_t used;
    for (;;) {
        ssize_t n = read(0, buf + used, sizeof buf - 1 - used);
        if (n == 0) { g_stop = 1; return; }          /* GUI closed */
        if (n < 0) return;                            /* EAGAIN: nothing yet */
        used += (size_t)n;
        buf[used] = 0;
        char *nl;
        while ((nl = strchr(buf, '\n'))) {
            *nl = 0;
            if (!strcmp(buf, "SWITCH")) g_pending_switch = 1;
            else if (!strncmp(buf, "MIRROR ", 7)) opt.mirror = atoi(buf + 7) != 0;
            else if (!strncmp(buf, "ROTATE ", 7)) opt.rotate180 = atoi(buf + 7) != 0;
            size_t rest = used - (size_t)(nl + 1 - buf);
            memmove(buf, nl + 1, rest);
            used = rest;
            buf[used] = 0;
        }
        if (used >= sizeof buf - 1) used = 0;         /* garbage; drop */
    }
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }

/* Runs a command (argv[0] looked up in PATH) with stdout captured into out. Returns exit status or -1. */
static int run_capture(char *const argv[], char *out, size_t outlen) {
    int pipefd[2];
    if (pipe(pipefd)) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return -1; }
    if (pid == 0) {
        dup2(pipefd[1], 1);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) dup2(devnull, 2);
        close(pipefd[0]);
        close(pipefd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pipefd[1]);
    size_t n = 0;
    ssize_t r;
    char discard[256];
    for (;;) {
        if (out && n + 1 < outlen) r = read(pipefd[0], out + n, outlen - 1 - n);
        else r = read(pipefd[0], discard, sizeof discard);
        if (r <= 0) break;
        if (out && n + 1 < outlen) n += (size_t)r;
    }
    if (out) out[n] = 0;
    close(pipefd[0]);
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* ---------- v4l2loopback output ---------- */

static int find_loopback(char *path, size_t len) {
    for (int i = 0; i < 64; i++) {
        char p[32];
        snprintf(p, sizeof p, "/dev/video%d", i);
        int fd = open(p, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;
        struct v4l2_capability cap;
        memset(&cap, 0, sizeof cap);
        int ok = ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 && strcmp((char *)cap.driver, "v4l2 loopback") == 0;
        close(fd);
        if (ok) { snprintf(path, len, "%s", p); return 0; }
    }
    return -1;
}

static int open_output(const char *path, int w, int h, int fps) {
    int fd = open(path, O_RDWR);
    if (fd < 0) { logmsg("cannot open %s: %s", path, strerror(errno)); return -1; }

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    f.fmt.pix.width = (uint32_t)w;
    f.fmt.pix.height = (uint32_t)h;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    f.fmt.pix.bytesperline = (uint32_t)w * 2;
    f.fmt.pix.sizeimage = (uint32_t)(w * h * 2);
    f.fmt.pix.colorspace = V4L2_COLORSPACE_SMPTE170M;
    f.fmt.pix.quantization = V4L2_QUANTIZATION_LIM_RANGE;
    if (ioctl(fd, VIDIOC_S_FMT, &f) < 0) {
        logmsg("cannot set format on %s: %s (is another program writing to it?)", path, strerror(errno));
        close(fd);
        return -1;
    }
    struct v4l2_streamparm parm;
    memset(&parm, 0, sizeof parm);
    parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    parm.parm.output.timeperframe.numerator = 1;
    parm.parm.output.timeperframe.denominator = (uint32_t)fps;
    ioctl(fd, VIDIOC_S_PARM, &parm); /* best effort */
    return fd;
}

/*
 * With exclusive_caps=1 the device only reports "capture" once a writer is
 * feeding it, but apps (Chrome/Teams, PipeWire) build their camera list from
 * udev events and won't look again by themselves. Re-announce the device now
 * that it is a camera. setup.sh's udev rule makes this sysfs file writable.
 */
static void announce_device(const char *path) {
    const char *name = strrchr(path, '/');
    char ue[128];
    snprintf(ue, sizeof ue, "/sys/class/video4linux/%s/uevent", name ? name + 1 : path);
    int fd = open(ue, O_WRONLY);
    if (fd < 0 || write(fd, "add", 3) != 3)
        logmsg("note: could not re-announce %s; run ./setup.sh again if video apps don't list it", path);
    if (fd >= 0) close(fd);
}

static int write_frame(int fd, const uint8_t *buf, size_t len) {
    while (len) {
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* ---------- colour conversion ---------- */

static uint8_t lut_y[256], lut_c[256];

static void init_luts(void) {
    /* JPEG is full range (0-255); webcams/V4L2 YUYV are limited range (16-235/240). */
    for (int i = 0; i < 256; i++) {
        lut_y[i] = (uint8_t)(16 + (i * 219 + 127) / 255);
        lut_c[i] = (uint8_t)(16 + (i * 224 + 127) / 255);
    }
}

/* Decoded JPEG (any sampling) -> YUYV of size w x h, scaling with nearest neighbour if needed. */
static void to_yuyv(const jpeg_image *img, uint8_t *out, int w, int h, int rot180, int mirror) {
    static int *xmap, *cxmap[3], xmap_w;
    int hflip = rot180 ^ mirror, vflip = rot180;

    if (xmap_w != w) {
        free(xmap);
        xmap = malloc(sizeof(int) * (size_t)w);
        for (int c = 1; c < 3; c++) { free(cxmap[c]); cxmap[c] = malloc(sizeof(int) * (size_t)w); }
        xmap_w = w;
    }
    for (int x = 0; x < w; x++) {
        int dx = hflip ? w - 1 - x : x;
        int sx = (int)((int64_t)dx * img->width / w);
        xmap[x] = sx;
        for (int c = 1; c < img->ncomp; c++) cxmap[c][x] = sx * img->hs[c] / img->hmax;
    }

    for (int y = 0; y < h; y++) {
        int dy = vflip ? h - 1 - y : y;
        int sy = (int)((int64_t)dy * img->height / h);
        const uint8_t *yr = img->plane[0] + (size_t)sy * img->stride[0];
        uint8_t *o = out + (size_t)y * w * 2;
        if (img->ncomp == 3) {
            const uint8_t *ur = img->plane[1] + (size_t)(sy * img->vs[1] / img->vmax) * img->stride[1];
            const uint8_t *vr = img->plane[2] + (size_t)(sy * img->vs[2] / img->vmax) * img->stride[2];
            for (int x = 0; x < w; x += 2) {
                o[0] = lut_y[yr[xmap[x]]];
                o[1] = lut_c[ur[cxmap[1][x]]];
                o[2] = lut_y[yr[xmap[x + 1]]];
                o[3] = lut_c[vr[cxmap[2][x]]];
                o += 4;
            }
        } else {
            for (int x = 0; x < w; x += 2) {
                o[0] = lut_y[yr[xmap[x]]];
                o[1] = 128;
                o[2] = lut_y[yr[xmap[x + 1]]];
                o[3] = 128;
                o += 4;
            }
        }
    }
}

/* "No signal" frame: dark grey with a slowly moving bar so apps know the feed is alive. */
static void placeholder(uint8_t *out, int w, int h, double t) {
    int bar = (int)(t * 40) % (h + 40) - 40;
    for (int y = 0; y < h; y++) {
        uint8_t yv = (y >= bar && y < bar + 40) ? 60 : 40;
        uint8_t *o = out + (size_t)y * w * 2;
        for (int x = 0; x < w; x += 2) { o[0] = yv; o[1] = 128; o[2] = yv; o[3] = 128; o += 4; }
    }
}

/* Small RGB copy of the output frame (exactly what video apps get) for the GUI preview. */
static void ui_preview(const uint8_t *yuyv, int w, int h) {
    static double last;
    static uint8_t *rgb;
    double t = now_s();
    if (!opt.ui || t - last < 0.066) return;          /* ~15 fps is plenty for a preview */
    last = t;
    int pw = w < 640 ? w : 640;
    int ph = (int)((int64_t)h * pw / w);
    if (!rgb) rgb = malloc((size_t)640 * 640 * 3 * 4);
    if (!rgb || (size_t)pw * ph > (size_t)640 * 640 * 4) return;
    uint8_t *o = rgb;
    for (int y = 0; y < ph; y++) {
        const uint8_t *row = yuyv + (size_t)(y * h / ph) * w * 2;
        for (int x = 0; x < pw; x++) {
            int sx = x * w / pw;
            const uint8_t *px = row + (sx & ~1) * 2;
            /* limited-range BT.601 -> RGB, fixed point */
            int c = ((sx & 1) ? px[2] : px[0]) - 16, d = px[1] - 128, e = px[3] - 128;
            int r = (298 * c + 409 * e + 128) >> 8;
            int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
            int b = (298 * c + 516 * d + 128) >> 8;
            *o++ = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
            *o++ = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
            *o++ = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
        }
    }
    char hdr[48];
    int n = snprintf(hdr, sizeof hdr, "PREVIEW %d %d\n", pw, ph);
    if (write_all(1, hdr, (size_t)n) || write_all(1, rgb, (size_t)pw * ph * 3)) g_stop = 1;
}

static int write_ppm(const char *path, const jpeg_image *img) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", img->width, img->height);
    for (int y = 0; y < img->height; y++) {
        for (int x = 0; x < img->width; x++) {
            int Y = img->plane[0][(size_t)y * img->stride[0] + x], U = 128, V = 128;
            if (img->ncomp == 3) {
                U = img->plane[1][(size_t)(y * img->vs[1] / img->vmax) * img->stride[1] + x * img->hs[1] / img->hmax];
                V = img->plane[2][(size_t)(y * img->vs[2] / img->vmax) * img->stride[2] + x * img->hs[2] / img->hmax];
            }
            int r = Y + (int)(1.402 * (V - 128));
            int g = Y - (int)(0.344136 * (U - 128) + 0.714136 * (V - 128));
            int b = Y + (int)(1.772 * (U - 128));
            unsigned char px[3] = {
                (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : r),
                (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : g),
                (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : b) };
            fwrite(px, 1, 3, f);
        }
    }
    return fclose(f);
}

/* ---------- connection ---------- */

static int tcp_connect(const char *ip, int port, int timeout_ms) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) { close(fd); return -1; }
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 && errno != EINPROGRESS) { close(fd); return -1; }
    struct pollfd p = { fd, POLLOUT, 0 };
    int err = 0;
    socklen_t el = sizeof err;
    if (poll(&p, 1, timeout_ms) != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) || err) {
        close(fd);
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    int rcv = 2 * 1024 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);
    return fd;
}

static int adb_has_device(void) {
    char out[4096];
    char *argv[] = { "adb", "devices", NULL };
    if (run_capture(argv, out, sizeof out) != 0) return 0;
    for (char *line = strtok(out, "\n"); line; line = strtok(NULL, "\n")) {
        size_t l = strlen(line);
        if (l > 7 && strcmp(line + l - 7, "\tdevice") == 0) return 1;
    }
    return 0;
}

static int adb_forward(int port) {
    char spec[32];
    snprintf(spec, sizeof spec, "tcp:%d", port);
    char *argv[] = { "adb", "forward", spec, spec, NULL };
    return run_capture(argv, NULL, 0);
}

static void adb_launch_app(void) {
    char *argv[] = { "adb", "shell", "am", "start", "-n", APP_ACTIVITY, NULL };
    run_capture(argv, NULL, 0);
}

static int beacon_socket(void) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(BEACON_PORT), .sin_addr.s_addr = INADDR_ANY };
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    return fd;
}

/* Drops beacons that queued up while we were streaming, so only fresh ones count. */
static void drain_beacons(int fd) {
    char buf[256];
    while (recv(fd, buf, sizeof buf, MSG_DONTWAIT) > 0) {}
}

/* Waits up to timeout_ms for a phone beacon. Fills ip/port/name on success. */
static int wait_beacon(int fd, int timeout_ms, char *ip, int *port, char *name, size_t namelen) {
    double deadline = now_s() + timeout_ms / 1000.0;
    for (;;) {
        int left = (int)((deadline - now_s()) * 1000);
        if (left <= 0) return -1;
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, left) != 1) return -1;
        char buf[256];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(fd, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) continue;
        buf[n] = 0;
        int ver = 0, prt = 0;
        char nm[128] = "";
        if (sscanf(buf, "WEBCAMDROID %d %d %127s", &ver, &prt, nm) >= 2 && ver == 1) {
            inet_ntop(AF_INET, &from.sin_addr, ip, INET_ADDRSTRLEN);
            *port = prt;
            snprintf(name, namelen, "%s", nm);
            return 0;
        }
    }
}

/* ---------- streaming ---------- */

typedef struct {
    int out_fd;              /* v4l2 device, -1 in snapshot mode */
    uint8_t *yuyv;           /* output frame buffer */
    size_t yuyv_len;
    int have_frame;          /* yuyv holds a real camera frame */
    double last_write;
    jpeg_image img;
} output;

static void feed_idle(output *o, int connected) {
    /* Keep the virtual camera alive while waiting so apps don't drop it. */
    ui_poll();
    double t = now_s();
    if (o->out_fd < 0 || t - o->last_write < 0.2) return;
    if (!connected || !o->have_frame) {
        placeholder(o->yuyv, opt.width, opt.height, t);
        o->have_frame = 0;
    }
    write_frame(o->out_fd, o->yuyv, o->yuyv_len);
    o->last_write = t;
}

/* Reads exactly len bytes, feeding the idle frame while waiting. Returns 0, or -1 on error/timeout. */
static int read_full(int fd, uint8_t *buf, size_t len, output *o, double timeout_s) {
    double last_data = now_s();
    while (len && !g_stop) {
        struct pollfd p = { fd, POLLIN, 0 };
        int r = poll(&p, 1, 100);
        if (r < 0 && errno != EINTR) return -1;
        if (r <= 0) {
            feed_idle(o, 1);
            if (now_s() - last_data > timeout_s) { errno = ETIMEDOUT; return -1; }
            continue;
        }
        ssize_t n = recv(fd, buf, len, 0);
        if (n == 0) { errno = ECONNRESET; return -1; }
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -1;
        }
        buf += n;
        len -= (size_t)n;
        last_data = now_s();
    }
    return g_stop ? -1 : 0;
}

static int read_line(int fd, char *line, size_t len, output *o) {
    size_t i = 0;
    while (i + 1 < len) {
        uint8_t c;
        if (read_full(fd, &c, 1, o, 5.0)) return -1;
        if (c == '\n') break;
        line[i++] = (char)c;
    }
    line[i] = 0;
    return 0;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* Streams from a connected socket until it fails. Returns 1 if at least one frame arrived. */
static int stream(int fd, output *o, const char *via) {
    char hello[64];
    snprintf(hello, sizeof hello, "WCD 1 %d %d %d\n", opt.width, opt.height, opt.fps);
    if (send(fd, hello, strlen(hello), MSG_NOSIGNAL) < 0) return 0;

    char line[128];
    int pw = 0, ph = 0, ver = 0;
    if (read_line(fd, line, sizeof line, o) || sscanf(line, "OK %d %d %d", &ver, &pw, &ph) != 3) return 0;
    logmsg("connected via %s, phone sends %dx%d -> %s %dx%d", via, pw, ph,
           opt.snapshot ? opt.snapshot : opt.device, opt.width, opt.height);
    { char st[64]; snprintf(st, sizeof st, "connected %.50s", via); ui_state(st); }
    g_pending_switch = 0;

    static uint8_t *jpg;
    static size_t jpg_cap;
    uint8_t hdr[12];
    int frames = 0, total = 0;
    double window = now_s();
    size_t bytes = 0;

    while (!g_stop) {
        if (read_full(fd, hdr, sizeof hdr, o, 5.0)) {
            if (!g_stop) logmsg("connection lost (%s)", strerror(errno));
            break;
        }
        uint32_t len = rd32(hdr);
        if (len == 0) {
            logmsg("WebCamDroid was stopped on the phone; waiting until it is opened again");
            g_phone_stopped = 1;
            ui_state("phone-stopped");
            break;
        }
        if (len > MAX_FRAME) { logmsg("bad frame length %u", len); break; }
        if (jpg_cap < len) {
            uint8_t *n = realloc(jpg, len);
            if (!n) break;
            jpg = n;
            jpg_cap = len;
        }
        if (read_full(fd, jpg, len, o, 5.0)) {
            if (!g_stop) logmsg("connection lost (%s)", strerror(errno));
            break;
        }
        if (jpeg_decode(jpg, len, &o->img)) {
            logmsg("skipping undecodable frame: %s", jpeg_error());
            continue;
        }
        total++;
        g_phone_stopped = 0; /* the app is running again */
        if (opt.snapshot) {
            if (write_ppm(opt.snapshot, &o->img)) logmsg("cannot write %s", opt.snapshot);
            else logmsg("wrote %s (%dx%d)", opt.snapshot, o->img.width, o->img.height);
            g_stop = 1;
            break;
        }
        to_yuyv(&o->img, o->yuyv, opt.width, opt.height, opt.rotate180, opt.mirror);
        o->have_frame = 1;
        if (write_frame(o->out_fd, o->yuyv, o->yuyv_len)) {
            logmsg("write to %s failed: %s", opt.device, strerror(errno));
            g_stop = 1;
            break;
        }
        o->last_write = now_s();
        ui_preview(o->yuyv, opt.width, opt.height);
        ui_poll();
        if (g_pending_switch) {
            g_pending_switch = 0;
            send(fd, "SWITCH\n", 7, MSG_NOSIGNAL);
        }

        frames++;
        bytes += len;
        double t = now_s();
        if (t - window >= 1.0) {
            if (opt.ui)
                ui_msg("STATS %.1f %.1f %d %d", frames / (t - window), bytes * 8 / (t - window) / 1e6,
                       o->img.width, o->img.height);
            else
                fprintf(stderr, "\r\033[K%s  %.1f fps  %.1f Mbit/s  %ux%u", via, frames / (t - window),
                        bytes * 8 / (t - window) / 1e6, (unsigned)o->img.width, (unsigned)o->img.height);
            frames = 0;
            bytes = 0;
            window = t;
        }
    }
    return total > 0;
}

/* ---------- main ---------- */

static void usage(void) {
    fprintf(stderr,
        "webcamdroid " VERSION " - use your Android phone as a webcam\n\n"
        "usage: webcamdroid [options]\n\n"
        "  (no option)        auto: USB if a phone is connected over adb, otherwise WiFi\n"
        "  -u, --usb          USB only (needs adb and USB debugging)\n"
        "  -w, --wifi [IP]    WiFi only; finds the phone automatically unless IP is given\n"
        "  -p, --port N       phone TCP port (default %d)\n"
        "  -d, --device PATH  v4l2loopback device (default: first one found)\n"
        "  -s, --size WxH     output size (default 1280x720)\n"
        "  -f, --fps N        frame rate to request (default 30)\n"
        "      --rotate180    rotate the picture (phone mounted upside down)\n"
        "      --mirror       mirror the picture horizontally\n"
        "      --snapshot F   save one frame as a PPM image and exit (connection test)\n"
        "  -h, --help\n", DEFAULT_PORT);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "-u") || !strcmp(a, "--usb")) opt.mode = MODE_USB;
        else if (!strcmp(a, "-w") || !strcmp(a, "--wifi")) {
            opt.mode = MODE_WIFI;
            if (next && next[0] != '-') opt.host = argv[++i];
        }
        else if ((!strcmp(a, "-p") || !strcmp(a, "--port")) && next) opt.port = atoi(argv[++i]);
        else if ((!strcmp(a, "-d") || !strcmp(a, "--device")) && next) opt.device = argv[++i];
        else if ((!strcmp(a, "-s") || !strcmp(a, "--size")) && next) {
            if (sscanf(argv[++i], "%dx%d", &opt.width, &opt.height) != 2) { usage(); return 2; }
        }
        else if ((!strcmp(a, "-f") || !strcmp(a, "--fps")) && next) opt.fps = atoi(argv[++i]);
        else if (!strcmp(a, "--rotate180")) opt.rotate180 = 1;
        else if (!strcmp(a, "--mirror")) opt.mirror = 1;
        else if (!strcmp(a, "--snapshot") && next) opt.snapshot = argv[++i];
        else if (!strcmp(a, "-v")) opt.verbose = 1;
        else if (!strcmp(a, "--ui")) opt.ui = 1;
        else { usage(); return !strcmp(a, "-h") || !strcmp(a, "--help") ? 0 : 2; }
    }
    if (opt.width < 16 || opt.height < 16 || opt.width % 2 || opt.fps < 1 || opt.fps > 120) {
        fprintf(stderr, "invalid size or fps\n");
        return 2;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
    init_luts();
    if (opt.ui) fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);

    output o;
    memset(&o, 0, sizeof o);
    o.out_fd = -1;
    o.yuyv_len = (size_t)opt.width * opt.height * 2;
    o.yuyv = malloc(o.yuyv_len);
    if (!o.yuyv) return 1;

    static char devpath[64];
    if (!opt.snapshot) {
        if (!opt.device) {
            if (find_loopback(devpath, sizeof devpath)) {
                ui_msg("ERROR nodevice virtual camera is not set up");
                fprintf(stderr,
                    "No virtual camera device found. Load the v4l2loopback kernel module first:\n\n"
                    "  sudo modprobe v4l2loopback devices=1 video_nr=10 card_label=WebCamDroid exclusive_caps=1\n\n"
                    "or run ./setup.sh once to load it now and on every boot.\n");
                return 1;
            }
            opt.device = devpath;
        }
        o.out_fd = open_output(opt.device, opt.width, opt.height, opt.fps);
        if (o.out_fd < 0) {
            ui_msg("ERROR device cannot use %s (is another program using it?)", opt.device);
            return 1;
        }
        logmsg("virtual camera: %s (%dx%d YUYV)", opt.device, opt.width, opt.height);
        placeholder(o.yuyv, opt.width, opt.height, now_s());
        write_frame(o.out_fd, o.yuyv, o.yuyv_len); /* now it reports "capture"... */
        o.last_write = now_s();
        announce_device(opt.device);               /* ...so tell running apps */
    }

    int beacon_fd = -1;
    double last_launch = 0;
    int waiting_logged = 0;

    while (!g_stop) {
        feed_idle(&o, 0);

        int use_usb = opt.mode == MODE_USB || (opt.mode == MODE_AUTO && adb_has_device());
        int fd = -1;
        char via[192];

        if (use_usb) {
            if (adb_forward(opt.port) != 0) {
                if (!waiting_logged++) logmsg("waiting for phone on USB (is USB debugging allowed?)...");
                ui_state("waiting-usb");
            } else {
                fd = tcp_connect("127.0.0.1", opt.port, 1000);
                snprintf(via, sizeof via, "USB");
            }
        } else if (opt.host) {
            fd = tcp_connect(opt.host, opt.port, 1000);
            snprintf(via, sizeof via, "WiFi %s", opt.host);
            if (fd < 0 && !waiting_logged++) logmsg("waiting for phone at %s:%d...", opt.host, opt.port);
            if (fd < 0) ui_state("waiting-ip");
        } else {
            if (beacon_fd < 0) beacon_fd = beacon_socket();
            char ip[INET_ADDRSTRLEN], name[128];
            int port;
            if (!waiting_logged++)
                logmsg("searching for the phone on WiFi (open the WebCamDroid app; same network)...");
            ui_state("searching");
            drain_beacons(beacon_fd);
            /* Short waits so the placeholder frame keeps flowing. */
            for (int k = 0; k < 5 && fd < 0 && !g_stop; k++) {
                feed_idle(&o, 0);
                if (wait_beacon(beacon_fd, 200, ip, &port, name, sizeof name) == 0) {
                    fd = tcp_connect(ip, port, 1000);
                    snprintf(via, sizeof via, "WiFi %s (%s)", ip, name);
                }
            }
        }

        if (fd >= 0) {
            int got = stream(fd, &o, via);
            close(fd);
            if (got) {
                waiting_logged = 0;
                ui_state("disconnected");
            }
            if (!got && use_usb && !g_phone_stopped && now_s() - last_launch > 10) {
                /* Forward is up but the app isn't answering: start it on the phone. */
                logmsg("starting the WebCamDroid app on the phone...");
                adb_launch_app();
                last_launch = now_s();
            }
            o.have_frame = 0; /* show placeholder until the next connection */
        }

        /* Back off ~1s between attempts while keeping the device fed. */
        for (int k = 0; k < 10 && !g_stop; k++) {
            feed_idle(&o, 0);
            usleep(100000);
        }
    }
    fprintf(stderr, "\n");
    if (o.out_fd >= 0) close(o.out_fd);
    jpeg_free(&o.img);
    free(o.yuyv);
    return 0;
}
