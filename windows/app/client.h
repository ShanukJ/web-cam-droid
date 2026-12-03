/*
 * The streaming client: finds the phone (USB through adb, or Wi-Fi through
 * the discovery beacon), speaks PROTOCOL.md, decodes the JPEG frames and
 * writes them into the shared section the virtual camera reads. Runs on its
 * own thread; reports to the window with posted messages.
 */
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

enum class ConnectMode { Auto, Usb, Wifi };

struct ClientOptions {
    ConnectMode mode = ConnectMode::Auto;
    std::string host;   /* Wi-Fi: fixed phone IP, or empty to discover */
    int port = 8765;
    int width = 1280, height = 720, fps = 30;
    bool mirror = false, rotate180 = false;
    /* Development: no virtual camera; feed only the Local section, so the DirectShow filter can be
       tested without installing. */
    bool dev_local = false;
};

/* Posted to the notify window. lParam payloads are heap-allocated; the receiver deletes them. */
enum : UINT {
    WM_CLIENT_STATE = WM_APP + 1,   /* wParam: ClientState, lParam: std::wstring* detail (may be empty) */
    WM_CLIENT_LOG,                  /* lParam: std::wstring* */
    WM_CLIENT_STATS,                /* lParam: ClientStats* */
    WM_CLIENT_PREVIEW,              /* a new preview is ready: call Client::TakePreview */
    WM_CLIENT_EXITED,               /* wParam: 0 = stopped normally, 1 = error; lParam: std::wstring* reason */
};

enum class ClientState { Searching, WaitingUsb, WaitingIp, Connected, Disconnected, PhoneStopped, NoAdb };

struct ClientStats {
    double fps, mbps;
    int width, height;   /* what the phone sends */
};

class Client {
public:
    explicit Client(HWND notify) : notify_(notify) {}
    void SetNotify(HWND notify) { notify_ = notify; }
    ~Client() { Stop(); }

    bool Start(const ClientOptions &opt);
    void Stop();
    bool Running() const { return thread_ != nullptr; }

    void SwitchCamera() { switch_pending_ = true; }
    void SetMirror(bool on) { mirror_ = on; }
    void SetRotate180(bool on) { rotate180_ = on; }

    /* Copies the newest preview (top-down BGRA). Returns false if there is none. */
    bool TakePreview(std::vector<uint8_t> &bgra, int &w, int &h);

private:
    static DWORD WINAPI ThreadProc(void *self);

    HWND notify_;
    HANDLE thread_ = nullptr;
    HANDLE stop_event_ = nullptr;
    ClientOptions opt_;
    std::atomic<bool> switch_pending_{ false }, mirror_{ false }, rotate180_{ false };

    std::mutex preview_lock_;
    std::vector<uint8_t> preview_;
    int preview_w_ = 0, preview_h_ = 0;
    std::atomic<bool> preview_posted_{ false };

    friend class Session;
};
