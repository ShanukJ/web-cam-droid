/*
 * Windows port of linux/webcamdroid.c's connection handling. The protocol is
 * in ../../PROTOCOL.md. Instead of a v4l2loopback device, frames go to the
 * shared section in ../common/framebuf.h that the virtual camera DLL reads.
 */
#include <winsock2.h>
#include <ws2tcpip.h>

#include "client.h"

#include <mfapi.h>

#include <cstdarg>
#include <cstdio>
#include <memory>

#include "../common/framebuf.h"
#include "vcam.h"

extern "C" {
#include "../../linux/jpeg.h"
}

namespace {

const char kAppActivity[] = "com.webcamdroid/.MainActivity";
const int kBeaconPort = 8766;
const uint32_t kMaxFrame = 16 * 1024 * 1024;

std::wstring Widen(const std::string &s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

/* ---------------------------------------------------------------- adb */

bool FileExists(const std::wstring &path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring EnvPath(const wchar_t *var, const wchar_t *suffix) {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(var, buf, MAX_PATH);
    return (n && n < MAX_PATH) ? std::wstring(buf) + suffix : std::wstring();
}

/* adb.exe next to the app, in PATH, in the Android SDK, or where winget puts it. */
std::wstring FindAdb() {
    wchar_t self[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (n && n < MAX_PATH) {
        std::wstring dir(self);
        dir.resize(dir.find_last_of(L'\\') + 1);
        if (FileExists(dir + L"adb.exe")) return dir + L"adb.exe";
    }
    wchar_t found[MAX_PATH];
    if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    const std::wstring candidates[] = {
        EnvPath(L"ANDROID_HOME", L"\\platform-tools\\adb.exe"),
        EnvPath(L"ANDROID_SDK_ROOT", L"\\platform-tools\\adb.exe"),
        EnvPath(L"LOCALAPPDATA", L"\\Android\\Sdk\\platform-tools\\adb.exe"),
        EnvPath(L"LOCALAPPDATA", L"\\Microsoft\\WinGet\\Links\\adb.exe"),
    };
    for (const auto &c : candidates)
        if (!c.empty() && FileExists(c)) return c;
    std::wstring packages = EnvPath(L"LOCALAPPDATA", L"\\Microsoft\\WinGet\\Packages\\");
    if (!packages.empty()) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((packages + L"Google.PlatformTools*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            std::wstring path = packages + fd.cFileName + L"\\platform-tools\\adb.exe";
            FindClose(h);
            if (FileExists(path)) return path;
        }
    }
    return {};
}

/*
 * Runs a program without a console window and returns its exit code (-1 on
 * failure or timeout), with stdout in *out. Doesn't wait for the pipe to
 * close: when adb starts its background server, the server can inherit the
 * pipe and keep it open for hours.
 */
int RunCapture(const std::wstring &exe, const std::wstring &args, std::string *out, DWORD timeout_ms = 10000) {
    if (out) out->clear();
    SECURITY_ATTRIBUTES sa = { sizeof sa, nullptr, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);

    /* Pass only these two handles to the child, not every inheritable handle we own. */
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::unique_ptr<uint8_t[]> attr_buf(new uint8_t[attr_size]);
    auto attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf.get();
    HANDLE inherit[2] = { wr, nul };
    bool attrs_ok = InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) &&
                    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                                              (nul != INVALID_HANDLE_VALUE ? 2 : 1) * sizeof(HANDLE), nullptr, nullptr);

    STARTUPINFOEXW si = {};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul;
    si.StartupInfo.hStdOutput = wr;
    si.StartupInfo.hStdError = nul;
    si.lpAttributeList = attrs_ok ? attrs : nullptr;
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | (attrs_ok ? EXTENDED_STARTUPINFO_PRESENT : 0), nullptr, nullptr,
                             &si.StartupInfo, &pi);
    if (attrs_ok) DeleteProcThreadAttributeList(attrs);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        return -1;
    }

    auto drain = [&] {
        DWORD avail = 0, got = 0;
        char buf[4096];
        while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
            if (!ReadFile(rd, buf, avail < sizeof buf ? avail : sizeof buf, &got, nullptr) || !got) break;
            if (out && out->size() < 65536) out->append(buf, got);
        }
    };
    ULONGLONG start = GetTickCount64();
    int code = -1;
    for (;;) {
        drain();
        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
            drain();
            DWORD c;
            if (GetExitCodeProcess(pi.hProcess, &c)) code = (int)c;
            break;
        }
        if (GetTickCount64() - start > timeout_ms) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    return code;
}

/* ---------------------------------------------------------------- shared memory output */

class FrameOutput {
public:
    /* local: also create the Local\ section for the Windows 10 DirectShow filter. */
    explicit FrameOutput(bool local) : local_(local) {
        if (local_) {
            local_map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, WCD_SHM_SIZE, WCD_SHM_LOCAL);
            if (local_map_) local_hdr_ = (wcd_shm_header *)MapViewOfFile(local_map_, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        }
    }
    ~FrameOutput() {
        ForEach([](wcd_shm_header *h) { wcd_shm_idle(h); InterlockedExchange64(&h->heartbeat_ms, 0); });
        if (local_hdr_) UnmapViewOfFile(local_hdr_);
        if (local_map_) CloseHandle(local_map_);
        if (global_hdr_) UnmapViewOfFile(global_hdr_);
        if (global_map_) CloseHandle(global_map_);
    }
    bool Ok() const { return !local_ || local_hdr_; }

    void Write(const uint8_t *nv12, int w, int h, int fps) {
        ForEach([&](wcd_shm_header *s) { wcd_shm_write(s, nv12, (uint32_t)w, (uint32_t)h, (uint32_t)fps); });
    }
    void Idle() { ForEach([](wcd_shm_header *s) { wcd_shm_idle(s); }); }
    void Heartbeat() { ForEach([](wcd_shm_header *s) { wcd_shm_heartbeat(s); }); }

private:
    template <class F> void ForEach(F f) {
        OpenGlobal();
        if (local_hdr_) f(local_hdr_);
        if (global_hdr_) f(global_hdr_);
    }

    /* Frame Server creates the Global\ section when a video app opens the camera. */
    void OpenGlobal() {
        if (global_hdr_ || local_) return;
        ULONGLONG now = GetTickCount64();
        if (now - last_try_ < 500) return;
        last_try_ = now;
        global_map_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, WCD_SHM_GLOBAL);
        if (!global_map_) return;
        global_hdr_ = (wcd_shm_header *)MapViewOfFile(global_map_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, WCD_SHM_SIZE);
        if (!global_hdr_) {
            CloseHandle(global_map_);
            global_map_ = nullptr;
        }
    }

    bool local_;
    HANDLE local_map_ = nullptr, global_map_ = nullptr;
    wcd_shm_header *local_hdr_ = nullptr, *global_hdr_ = nullptr;
    ULONGLONG last_try_ = 0;
};

/* ---------------------------------------------------------------- pixels */

uint8_t g_lut_y[256], g_lut_c[256];

void InitLuts() {
    /* JPEG is full range (0-255); webcam NV12 is limited range (16-235/240). */
    for (int i = 0; i < 256; i++) {
        g_lut_y[i] = (uint8_t)(16 + (i * 219 + 127) / 255);
        g_lut_c[i] = (uint8_t)(16 + (i * 224 + 127) / 255);
    }
}

/* Decoded JPEG (any sampling) -> NV12 w x h, cropped to the output's shape, scaled with nearest neighbour. */
void JpegToNV12(const jpeg_image *img, uint8_t *out, int w, int h, bool rot180, bool mirror) {
    static std::vector<int> xmap, cxmap1, cxmap2;
    int hflip = rot180 ^ mirror, vflip = rot180;
    int x0, y0, cw, ch;
    wcd_crop_rect(img->width, img->height, w, h, &x0, &y0, &cw, &ch);
    xmap.resize(w);
    cxmap1.resize(w);
    cxmap2.resize(w);
    for (int x = 0; x < w; x++) {
        int dx = hflip ? w - 1 - x : x;
        int sx = x0 + (int)((int64_t)dx * cw / w);
        xmap[x] = sx;
        if (img->ncomp == 3) {
            cxmap1[x] = sx * img->hs[1] / img->hmax;
            cxmap2[x] = sx * img->hs[2] / img->hmax;
        }
    }
    uint8_t *uv = out + (size_t)w * h;
    for (int y = 0; y < h; y++) {
        int dy = vflip ? h - 1 - y : y;
        int sy = y0 + (int)((int64_t)dy * ch / h);
        const uint8_t *yr = img->plane[0] + (size_t)sy * img->stride[0];
        uint8_t *o = out + (size_t)y * w;
        for (int x = 0; x < w; x++) o[x] = g_lut_y[yr[xmap[x]]];
        if (y & 1) continue;
        uint8_t *c = uv + (size_t)(y / 2) * w;
        if (img->ncomp == 3) {
            const uint8_t *ur = img->plane[1] + (size_t)(sy * img->vs[1] / img->vmax) * img->stride[1];
            const uint8_t *vr = img->plane[2] + (size_t)(sy * img->vs[2] / img->vmax) * img->stride[2];
            for (int x = 0; x < w; x += 2) {
                c[x] = g_lut_c[ur[cxmap1[x]]];
                c[x + 1] = g_lut_c[vr[cxmap2[x]]];
            }
        } else {
            memset(c, 128, (size_t)w);
        }
    }
}

/* Small top-down BGRA copy of the NV12 output (exactly what video apps get), for the preview. */
void NV12ToPreview(const uint8_t *nv12, int w, int h, std::vector<uint8_t> &bgra, int &pw, int &ph) {
    pw = w < 640 ? w : 640;
    ph = (int)((int64_t)h * pw / w);
    bgra.resize((size_t)pw * ph * 4);
    const uint8_t *uvp = nv12 + (size_t)w * h;
    uint8_t *o = bgra.data();
    for (int y = 0; y < ph; y++) {
        int sy = y * h / ph;
        const uint8_t *yr = nv12 + (size_t)sy * w, *cr = uvp + (size_t)(sy / 2) * w;
        for (int x = 0; x < pw; x++) {
            int sx = x * w / pw;
            int c = yr[sx] - 16, d = cr[sx & ~1] - 128, e = cr[(sx & ~1) + 1] - 128;
            int r = (298 * c + 409 * e + 128) >> 8;
            int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
            int b = (298 * c + 516 * d + 128) >> 8;
            *o++ = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
            *o++ = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
            *o++ = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
            *o++ = 255;
        }
    }
}

/* ---------------------------------------------------------------- sockets */

void CloseSocket(SOCKET &s) {
    if (s != INVALID_SOCKET) closesocket(s);
    s = INVALID_SOCKET;
}

SOCKET TcpConnect(const char *ip, int port, int timeout_ms) {
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) return INVALID_SOCKET;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return s;
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    if (connect(s, (sockaddr *)&a, sizeof a) == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) {
        CloseSocket(s);
        return s;
    }
    fd_set wfds, efds;
    FD_ZERO(&wfds);
    FD_ZERO(&efds);
    FD_SET(s, &wfds);
    FD_SET(s, &efds);
    timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int err = 0, len = sizeof err;
    if (select(0, nullptr, &wfds, &efds, &tv) != 1 || !FD_ISSET(s, &wfds) ||
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &len) || err) {
        CloseSocket(s);
        return s;
    }
    nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    BOOL one = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    int rcv = 2 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcv, sizeof rcv);
    return s;
}

SOCKET BeaconSocket() {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return s;
    BOOL one = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(kBeaconPort);
    a.sin_addr.s_addr = INADDR_ANY;
    if (bind(s, (sockaddr *)&a, sizeof a) == SOCKET_ERROR) CloseSocket(s);
    return s;
}

bool Readable(SOCKET s, int timeout_ms) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    return select(0, &fds, nullptr, nullptr, &tv) == 1;
}

/* Drops beacons that queued up while we were streaming, so only fresh ones count. */
void DrainBeacons(SOCKET s) {
    char buf[256];
    while (Readable(s, 0) && recv(s, buf, sizeof buf, 0) > 0) {}
}

/* Waits up to timeout_ms for a phone beacon. */
bool WaitBeacon(SOCKET s, int timeout_ms, char ip[INET_ADDRSTRLEN], int *port, std::string *name) {
    double deadline = wcd_now_s() + timeout_ms / 1000.0;
    for (;;) {
        int left = (int)((deadline - wcd_now_s()) * 1000);
        if (left <= 0 || !Readable(s, left)) return false;
        char buf[256];
        sockaddr_in from;
        int fl = sizeof from;
        int n = recvfrom(s, buf, sizeof buf - 1, 0, (sockaddr *)&from, &fl);
        if (n <= 0) continue;
        buf[n] = 0;
        int ver = 0, prt = 0;
        char nm[128] = "";
        if (sscanf_s(buf, "WEBCAMDROID %d %d %127s", &ver, &prt, nm, (unsigned)sizeof nm) >= 2 && ver == 1 &&
            prt > 0 && prt < 65536) {
            inet_ntop(AF_INET, &from.sin_addr, ip, INET_ADDRSTRLEN);
            *port = prt;
            *name = nm;
            return true;
        }
    }
}

uint32_t Rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

} // namespace

/* ---------------------------------------------------------------- session */

class Session {
public:
    explicit Session(Client &c, HANDLE stop) : c_(c), stop_(stop), opt_(c.opt_), out_(c.opt_.dev_local || !UseMediaFoundationCamera()) {
        nv12_.resize((size_t)opt_.width * opt_.height * 3 / 2);
    }
    ~Session() { jpeg_free(&img_); }

    /* Returns an error message, or empty when stopped normally. */
    std::wstring Run();

private:
    bool Stopping() { return WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0; }

    void Log(const wchar_t *fmt, ...) {
        wchar_t buf[512];
        va_list ap;
        va_start(ap, fmt);
        _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
        va_end(ap);
        PostMessageW(c_.notify_, WM_CLIENT_LOG, 0, (LPARAM) new std::wstring(buf));
    }

    void State(ClientState s, const std::wstring &detail = L"") {
        if (s == state_ && detail == state_detail_) return;
        state_ = s;
        state_detail_ = detail;
        PostMessageW(c_.notify_, WM_CLIENT_STATE, (WPARAM)s, (LPARAM) new std::wstring(detail));
    }

    /* Keeps the virtual camera informed while there is no new frame. */
    void FeedIdle(bool connected) {
        double t = wcd_now_s();
        if (t - last_feed_ < 0.2) return;
        last_feed_ = t;
        if (connected && have_frame_) out_.Heartbeat();
        else out_.Idle();
    }

    /* Waits up to ms while feeding the camera. False if we're stopping. */
    bool Pause(DWORD ms) {
        ULONGLONG end = GetTickCount64() + ms;
        for (;;) {
            FeedIdle(false);
            ULONGLONG now = GetTickCount64();
            if (now >= end) return !Stopping();
            DWORD left = (DWORD)(end - now);
            if (WaitForSingleObject(stop_, left < 100 ? left : 100) == WAIT_OBJECT_0) return false;
        }
    }

    bool ReadFull(SOCKET s, uint8_t *buf, size_t len, double timeout_s) {
        double last_data = wcd_now_s();
        while (len) {
            if (Stopping()) return false;
            if (!Readable(s, 100)) {
                FeedIdle(true);
                if (wcd_now_s() - last_data > timeout_s) {
                    error_ = L"timed out";
                    return false;
                }
                continue;
            }
            int n = recv(s, (char *)buf, len > 1 << 30 ? 1 << 30 : (int)len, 0);
            if (n <= 0) {
                error_ = n == 0 ? L"closed by the phone" : L"network error";
                return false;
            }
            buf += n;
            len -= (size_t)n;
            last_data = wcd_now_s();
        }
        return true;
    }

    bool ReadLine(SOCKET s, char *line, size_t len) {
        size_t i = 0;
        while (i + 1 < len) {
            uint8_t c;
            if (!ReadFull(s, &c, 1, 5.0)) return false;
            if (c == '\n') break;
            line[i++] = (char)c;
        }
        line[i] = 0;
        return true;
    }

    bool UsbHasDevice() {
        if (adb_.empty()) return false;
        std::string out;
        if (RunCapture(adb_, L"devices", &out) != 0) return false;
        size_t pos = 0;
        while (pos < out.size()) {
            size_t end = out.find('\n', pos);
            std::string line = out.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            pos = end == std::string::npos ? out.size() : end + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.size() > 7 && line.compare(line.size() - 7, 7, "\tdevice") == 0) return true;
        }
        return false;
    }

    void RefreshAdb() {
        ULONGLONG now = GetTickCount64();
        if (!adb_.empty() || now - adb_checked_ < 10000) return;
        adb_checked_ = now;
        adb_ = FindAdb();
    }

    bool Stream(SOCKET s, const std::wstring &via);

    Client &c_;
    HANDLE stop_;
    ClientOptions opt_;
    FrameOutput out_;
    jpeg_image img_ = {};
    std::vector<uint8_t> nv12_, jpg_, preview_;
    std::wstring adb_, error_, state_detail_;
    ULONGLONG adb_checked_ = 0;
    ClientState state_ = (ClientState)-1;
    double last_feed_ = 0, last_preview_ = 0;
    bool have_frame_ = false, phone_stopped_ = false;
};

bool Session::Stream(SOCKET s, const std::wstring &via) {
    char hello[64];
    int n = snprintf(hello, sizeof hello, "WCD 1 %d %d %d\n", opt_.width, opt_.height, opt_.fps);
    if (send(s, hello, n, 0) != n) return false;

    char line[128];
    int pw = 0, ph = 0, ver = 0;
    if (!ReadLine(s, line, sizeof line) || sscanf_s(line, "OK %d %d %d", &ver, &pw, &ph) != 3) return false;
    Log(L"Connected via %s; the phone sends %d×%d", via.c_str(), pw, ph);
    State(ClientState::Connected, via);
    c_.switch_pending_ = false;

    uint8_t hdr[12];
    int frames = 0, total = 0;
    double window = wcd_now_s();
    size_t bytes = 0;

    while (!Stopping()) {
        if (!ReadFull(s, hdr, sizeof hdr, 5.0)) {
            if (!Stopping()) Log(L"Connection lost (%s)", error_.c_str());
            break;
        }
        uint32_t len = Rd32(hdr);
        if (len == 0) {
            Log(L"WebCamDroid was stopped on the phone; waiting until it is opened again");
            phone_stopped_ = true;
            State(ClientState::PhoneStopped);
            break;
        }
        if (len > kMaxFrame) {
            Log(L"Bad frame length %u", len);
            break;
        }
        if (jpg_.size() < len) jpg_.resize(len);
        if (!ReadFull(s, jpg_.data(), len, 5.0)) {
            if (!Stopping()) Log(L"Connection lost (%s)", error_.c_str());
            break;
        }
        if (jpeg_decode(jpg_.data(), len, &img_)) {
            Log(L"Skipping a frame that could not be decoded: %hs", jpeg_error());
            continue;
        }
        total++;
        phone_stopped_ = false;
        JpegToNV12(&img_, nv12_.data(), opt_.width, opt_.height, c_.rotate180_, c_.mirror_);
        out_.Write(nv12_.data(), opt_.width, opt_.height, opt_.fps);
        have_frame_ = true;
        last_feed_ = wcd_now_s();

        double t = wcd_now_s();
        if (t - last_preview_ >= 0.066) {   /* ~15 fps is plenty for a preview */
            last_preview_ = t;
            int w, h;
            NV12ToPreview(nv12_.data(), opt_.width, opt_.height, preview_, w, h);
            {
                std::lock_guard<std::mutex> lock(c_.preview_lock_);
                c_.preview_.swap(preview_);
                c_.preview_w_ = w;
                c_.preview_h_ = h;
            }
            if (!c_.preview_posted_.exchange(true)) PostMessageW(c_.notify_, WM_CLIENT_PREVIEW, 0, 0);
        }
        if (c_.switch_pending_.exchange(false)) send(s, "SWITCH\n", 7, 0);

        frames++;
        bytes += len;
        if (t - window >= 1.0) {
            auto *st = new ClientStats{ frames / (t - window), bytes * 8 / (t - window) / 1e6, img_.width, img_.height };
            PostMessageW(c_.notify_, WM_CLIENT_STATS, 0, (LPARAM)st);
            frames = 0;
            bytes = 0;
            window = t;
        }
    }
    have_frame_ = false;
    return total > 0;
}

std::wstring Session::Run() {
    if (!out_.Ok()) return L"Could not create the shared video buffer: " + ErrorText(HRESULT_FROM_WIN32(GetLastError()));
    InitLuts();
    out_.Idle();

    VirtualCamera cam;
    if (!opt_.dev_local && UseMediaFoundationCamera()) {
        HRESULT hr = cam.Start();
        if (FAILED(hr)) {
            if (hr == E_ACCESSDENIED)
                return L"Windows blocked the virtual camera. Turn on Settings › Privacy & security › Camera › "
                       L"Camera access, then try again.";
            return L"Could not start the virtual camera: " + ErrorText(hr);
        }
    }

    SOCKET beacon = INVALID_SOCKET;
    double last_launch = -100;
    bool waiting_logged = false;
    std::string host = opt_.host;

    while (!Stopping()) {
        FeedIdle(false);
        RefreshAdb();

        bool use_usb = opt_.mode == ConnectMode::Usb || (opt_.mode == ConnectMode::Auto && UsbHasDevice());
        SOCKET s = INVALID_SOCKET;
        std::wstring via;

        if (use_usb) {
            wchar_t args[64];
            swprintf_s(args, L"forward tcp:%d tcp:%d", opt_.port, opt_.port);
            if (adb_.empty()) {
                if (!waiting_logged) Log(L"adb was not found. Install Android platform-tools to use USB.");
                waiting_logged = true;
                State(ClientState::NoAdb);
            } else if (RunCapture(adb_, args, nullptr) != 0) {
                if (!waiting_logged) Log(L"Waiting for the phone on USB (is USB debugging allowed?)…");
                waiting_logged = true;
                State(ClientState::WaitingUsb);
            } else {
                s = TcpConnect("127.0.0.1", opt_.port, 1000);
                via = L"USB";
            }
        } else if (!host.empty()) {
            s = TcpConnect(host.c_str(), opt_.port, 1000);
            via = L"Wi-Fi " + Widen(host);
            if (s == INVALID_SOCKET) {
                if (!waiting_logged) Log(L"Waiting for the phone at %hs:%d…", host.c_str(), opt_.port);
                waiting_logged = true;
                State(ClientState::WaitingIp, Widen(host));
            }
        } else {
            if (beacon == INVALID_SOCKET) beacon = BeaconSocket();
            if (!waiting_logged) Log(L"Searching for the phone on Wi-Fi (open the WebCamDroid app; same network)…");
            waiting_logged = true;
            State(ClientState::Searching);
            if (beacon != INVALID_SOCKET) {
                DrainBeacons(beacon);
                /* Short waits so the camera keeps getting fed. */
                for (int k = 0; k < 5 && s == INVALID_SOCKET && !Stopping(); k++) {
                    FeedIdle(false);
                    char ip[INET_ADDRSTRLEN];
                    int port;
                    std::string name;
                    if (WaitBeacon(beacon, 200, ip, &port, &name)) {
                        s = TcpConnect(ip, port, 1000);
                        via = L"Wi-Fi " + Widen(ip) + L" (" + Widen(name) + L")";
                    }
                }
            } else if (!Pause(1000)) {
                break;
            }
        }

        if (s != INVALID_SOCKET) {
            bool got = Stream(s, via);
            CloseSocket(s);
            if (got) {
                waiting_logged = false;
                if (!phone_stopped_) State(ClientState::Disconnected);
            }
            if (!got && use_usb && !phone_stopped_ && wcd_now_s() - last_launch > 10) {
                /* The forward is up but the app isn't answering: start it on the phone. */
                Log(L"Starting the WebCamDroid app on the phone…");
                RunCapture(adb_, std::wstring(L"shell am start -n ") + Widen(kAppActivity), nullptr);
                last_launch = wcd_now_s();
            }
        }
        if (!Pause(1000)) break;   /* back off between attempts */
    }
    CloseSocket(beacon);
    return {};
}

/* ---------------------------------------------------------------- Client */

bool Client::Start(const ClientOptions &opt) {
    if (thread_) return true;
    if (stop_event_) return false;   /* a Stop() is still waiting for the old thread */
    opt_ = opt;
    mirror_ = opt.mirror;
    rotate180_ = opt.rotate180;
    switch_pending_ = false;
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_) return false;
    thread_ = CreateThread(nullptr, 0, ThreadProc, this, 0, nullptr);
    if (!thread_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
        return false;
    }
    return true;
}

void Client::Stop() {
    HANDLE thread = thread_;
    if (!thread) return;
    thread_ = nullptr;   /* Running() is false from here, and a nested Stop() is a no-op */
    SetEvent(stop_event_);
    /* The thread posts to our window; keep pumping so a full queue can't deadlock us. */
    while (MsgWaitForMultipleObjects(1, &thread, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    CloseHandle(thread);
    CloseHandle(stop_event_);
    stop_event_ = nullptr;
    std::lock_guard<std::mutex> lock(preview_lock_);
    preview_.clear();
    preview_w_ = preview_h_ = 0;
}

bool Client::TakePreview(std::vector<uint8_t> &bgra, int &w, int &h) {
    preview_posted_ = false;
    std::lock_guard<std::mutex> lock(preview_lock_);
    if (preview_.empty()) return false;
    bgra = preview_;
    w = preview_w_;
    h = preview_h_;
    return true;
}

DWORD WINAPI Client::ThreadProc(void *self) {
    auto *c = (Client *)self;
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT mf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    std::wstring err;
    {
        Session session(*c, c->stop_event_);
        err = session.Run();
    }
    if (SUCCEEDED(mf)) MFShutdown();
    if (SUCCEEDED(co)) CoUninitialize();
    PostMessageW(c->notify_, WM_CLIENT_EXITED, err.empty() ? 0 : 1, (LPARAM) new std::wstring(err));
    return 0;
}


