/* Consumer side of the shared frame section, used by both camera implementations. */
#pragma once

#include <sddl.h>
#include <vector>

#include "../common/framebuf.h"

class FrameReader {
public:
    /* global: the Media Foundation source in Frame Server (creates Global\);
       otherwise the DirectShow filter in a video app (opens Local\). */
    explicit FrameReader(bool global) : global_(global), buf_((size_t)WCD_MAX_WIDTH * WCD_MAX_HEIGHT * 3 / 2) {}
    ~FrameReader() { Close(); }
    FrameReader(const FrameReader &) = delete;
    FrameReader &operator=(const FrameReader &) = delete;

    /* Refreshes the frame. Returns true if Frame()/Width()/Height() hold a live picture. */
    bool Update() {
        if (!hdr_) Open();
        live_ = hdr_ && wcd_shm_read(hdr_, &seq_, buf_.data(), &w_, &h_);
        return live_;
    }
    const uint8_t *Frame() const { return buf_.data(); }
    int Width() const { return (int)w_; }
    int Height() const { return (int)h_; }

    /* Writes the current picture (or the "no signal" frame) as NV12 of size w x h. */
    void RenderNV12(uint8_t *y, int ystride, uint8_t *uv, int uvstride, int w, int h) {
        if (Update()) wcd_nv12_to_nv12(Frame(), Width(), Height(), y, ystride, uv, uvstride, w, h);
        else wcd_placeholder_nv12(y, ystride, uv, uvstride, w, h, wcd_now_s());
    }

    void RenderYUY2(uint8_t *dst, int stride, int w, int h) {
        if (Update()) wcd_nv12_to_yuy2(Frame(), Width(), Height(), dst, stride, w, h);
        else wcd_placeholder_yuy2(dst, stride, w, h, wcd_now_s());
    }

private:
    void Open() {
        ULONGLONG now = GetTickCount64();
        if (now - last_try_ < 1000) return;   /* the app may not be running yet; retry each second */
        last_try_ = now;
        if (global_) {
            PSECURITY_DESCRIPTOR sd = nullptr;
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(WCD_SHM_SDDL, SDDL_REVISION_1, &sd, nullptr)) {
                SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
                map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, WCD_SHM_SIZE, WCD_SHM_GLOBAL);
                LocalFree(sd);
            }
            /* Without the privilege to create global objects, use one Frame Server already made. */
            if (!map_) map_ = OpenFileMappingW(FILE_MAP_READ, FALSE, WCD_SHM_GLOBAL);
        } else {
            map_ = OpenFileMappingW(FILE_MAP_READ, FALSE, WCD_SHM_LOCAL);
        }
        if (!map_) return;
        hdr_ = (wcd_shm_header *)MapViewOfFile(map_, FILE_MAP_READ, 0, 0, WCD_SHM_SIZE);
        if (!hdr_) Close();
    }

    void Close() {
        if (hdr_) UnmapViewOfFile(hdr_);
        if (map_) CloseHandle(map_);
        hdr_ = nullptr;
        map_ = nullptr;
    }

    bool global_;
    HANDLE map_ = nullptr;
    wcd_shm_header *hdr_ = nullptr;
    ULONGLONG last_try_ = 0;
    LONG seq_ = -1;
    uint32_t w_ = 0, h_ = 0;
    bool live_ = false;
    std::vector<uint8_t> buf_;
};
