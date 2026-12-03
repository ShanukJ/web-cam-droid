/*
 * WebCamDroid for Windows: the desktop app.
 *
 * A Win32 window with a live preview and the same settings as the Ubuntu app,
 * plus a notification-area (tray) icon so the camera keeps running when the
 * window is closed. The streaming itself happens in client.cpp; the virtual
 * camera that video apps see is the DLL in ../camera.
 */
#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>

#include <cwctype>
#include <memory>
#include <string>
#include <vector>

#include "client.h"
#include "icon.h"
#include "resource.h"
#include "vcam.h"

namespace {

const wchar_t kWindowClass[] = L"WebCamDroid.Window";
const wchar_t kPreviewClass[] = L"WebCamDroid.Preview";
const wchar_t kRegKey[] = L"Software\\WebCamDroid";
const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t kRunValue[] = L"WebCamDroid";

enum : UINT { WM_TRAY = WM_APP + 100, WM_SHOW_INSTANCE };

enum {
    IDC_PREVIEW = 100, IDC_START, IDC_SWITCH, IDC_STATUS, IDC_HINT, IDC_SETUP,
    IDC_GROUP_CONN, IDC_MODE_LABEL, IDC_MODE, IDC_HOST_LABEL, IDC_HOST,
    IDC_GROUP_VIDEO, IDC_RES_LABEL, IDC_RES, IDC_FPS_LABEL, IDC_FPS, IDC_MIRROR, IDC_ROTATE,
    IDC_GROUP_BG, IDC_BACKGROUND, IDC_LOGIN, IDC_AUTOSTART,
    IDM_SHOW = 200, IDM_TOGGLE, IDM_SWITCH, IDM_ABOUT, IDM_QUIT,
};

struct Choice { const wchar_t *value, *label; };
const Choice kModes[] = { { L"auto", L"Automatic" }, { L"usb", L"USB cable" }, { L"wifi", L"Wi‑Fi" } };
const Choice kSizes[] = { { L"640x480", L"640 × 480" },
                          { L"1280x720", L"1280 × 720 (HD)" },
                          { L"1920x1080", L"1920 × 1080 (Full HD)" } };
const int kRates[] = { 15, 24, 30 };

/* ---------------------------------------------------------------- settings */

struct Settings {
    std::wstring mode = L"auto", host, size = L"1280x720";
    int fps = 30;
    bool mirror = false, rotate180 = false;
    bool start_on_open = false, run_in_background = true, start_at_login = false, background_hint_shown = false;
};

DWORD ReadDword(const wchar_t *name, DWORD def) {
    DWORD v, n = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &n) ? def : v;
}

std::wstring ReadString(const wchar_t *name, const std::wstring &def) {
    wchar_t buf[256];
    DWORD n = sizeof buf;
    return RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_SZ, nullptr, buf, &n) ? def : std::wstring(buf);
}

void WriteDword(const wchar_t *name, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_DWORD, &v, sizeof v);
}

void WriteString(const wchar_t *name, const std::wstring &v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, name, REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

Settings LoadSettings() {
    Settings s;
    s.mode = ReadString(L"mode", s.mode);
    s.host = ReadString(L"host", s.host);
    s.size = ReadString(L"size", s.size);
    s.fps = (int)ReadDword(L"fps", s.fps);
    s.mirror = ReadDword(L"mirror", s.mirror) != 0;
    s.rotate180 = ReadDword(L"rotate180", s.rotate180) != 0;
    s.start_on_open = ReadDword(L"start_on_open", s.start_on_open) != 0;
    s.run_in_background = ReadDword(L"run_in_background", s.run_in_background) != 0;
    s.background_hint_shown = ReadDword(L"background_hint_shown", s.background_hint_shown) != 0;
    /* The login item itself is the source of truth: the user can remove it in Task Manager. */
    s.start_at_login = RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == 0;
    return s;
}

void SaveSettings(const Settings &s) {
    WriteString(L"mode", s.mode);
    WriteString(L"host", s.host);
    WriteString(L"size", s.size);
    WriteDword(L"fps", (DWORD)s.fps);
    WriteDword(L"mirror", s.mirror);
    WriteDword(L"rotate180", s.rotate180);
    WriteDword(L"start_on_open", s.start_on_open);
    WriteDword(L"run_in_background", s.run_in_background);
    WriteDword(L"background_hint_shown", s.background_hint_shown);
}

/* Adds or removes the login item that starts the app in the notification area, without a window. */
bool SetStartAtLogin(bool enabled) {
    if (!enabled) {
        LONG r = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
        return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
    }
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n == MAX_PATH) return false;
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --background";
    return RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, cmd.c_str(),
                           (DWORD)((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

/* ---------------------------------------------------------------- app */

class App {
public:
    App(HINSTANCE inst, bool background, bool dev_local)
        : inst_(inst), background_(background), dev_local_(dev_local), settings_(LoadSettings()) {}
    bool Create();
    int Loop();

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK PreviewProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(UINT, WPARAM, LPARAM);

    int Px(int v) const { return MulDiv(v, dpi_, 96); }
    HWND Item(int id) const { return GetDlgItem(hwnd_, id); }
    HWND AddControl(const wchar_t *cls, const wchar_t *text, DWORD style, int id, DWORD exstyle = 0);
    void CreateControls();
    void CreateFonts();
    void Layout();
    void LoadControls();

    void StartCamera();
    void StopCamera();
    void ToggleCamera() { client_.Running() ? StopCamera() : StartCamera(); }
    void RestartIfRunning();
    void UpdateUi();
    void ShowWindowNow();
    void HideToTray();
    void Quit();

    void AddTray();
    void UpdateTray();
    void ShowTrayMenu();
    void Notify(const wchar_t *title, const wchar_t *text);

    void PaintPreview(HDC dc, const RECT &rc);
    std::wstring StatusTitle() const;
    void WaitingText(std::wstring &title, std::wstring &hint) const;

    HINSTANCE inst_;
    bool background_, dev_local_;
    Settings settings_;
    HWND hwnd_ = nullptr, preview_ = nullptr;
    UINT dpi_ = 96;
    HFONT font_ = nullptr, title_font_ = nullptr, small_font_ = nullptr;
    HBRUSH bg_brush_ = nullptr;
    HICON icon_big_ = nullptr, icon_small_ = nullptr, tray_off_ = nullptr, tray_live_ = nullptr;
    UINT taskbar_created_ = 0;
    bool tray_added_ = false, quitting_ = false;

    Client client_{ nullptr };
    ClientState state_ = ClientState::Searching;
    std::wstring via_, stats_, status_, error_;
    std::vector<uint8_t> frame_;
    int frame_w_ = 0, frame_h_ = 0;
};

App *g_app;

bool App::Create() {
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    bg_brush_ = GetSysColorBrush(COLOR_WINDOW);

    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst_;
    wc.hIcon = LoadIconW(inst_, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = bg_brush_;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc)) return false;

    WNDCLASSEXW pc = { sizeof pc };
    pc.lpfnWndProc = PreviewProc;
    pc.hInstance = inst_;
    pc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pc.lpszClassName = kPreviewClass;
    if (!RegisterClassExW(&pc)) return false;

    taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    hwnd_ = CreateWindowExW(0, kWindowClass, L"WebCamDroid", style, CW_USEDEFAULT, CW_USEDEFAULT, 900, 520, nullptr,
                            nullptr, inst_, this);
    if (!hwnd_) return false;

    if (!background_) ShowWindowNow();
    if (settings_.start_on_open) StartCamera();
    else UpdateUi();
    return true;
}

HWND App::AddControl(const wchar_t *cls, const wchar_t *text, DWORD style, int id, DWORD exstyle) {
    return CreateWindowExW(exstyle, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd_,
                           (HMENU)(INT_PTR)id, inst_, nullptr);
}

void App::CreateControls() {
    preview_ = AddControl(kPreviewClass, L"", 0, IDC_PREVIEW);
    AddControl(WC_BUTTONW, L"Start", WS_TABSTOP | BS_DEFPUSHBUTTON, IDC_START);
    AddControl(WC_BUTTONW, L"Switch Camera", WS_TABSTOP | BS_PUSHBUTTON, IDC_SWITCH);
    AddControl(WC_STATICW, L"", SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, IDC_STATUS);
    AddControl(WC_STATICW, L"In Teams, Zoom or Meet, choose the camera named WebCamDroid.", SS_LEFT, IDC_HINT);
    AddControl(WC_STATICW, L"", SS_LEFT, IDC_SETUP);

    AddControl(WC_BUTTONW, L"Connection", BS_GROUPBOX, IDC_GROUP_CONN);
    AddControl(WC_STATICW, L"Connect using", SS_LEFT, IDC_MODE_LABEL);
    AddControl(WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, IDC_MODE);
    AddControl(WC_STATICW, L"Phone IP address (optional)", SS_LEFT, IDC_HOST_LABEL);
    HWND host = AddControl(WC_EDITW, L"", WS_TABSTOP | ES_AUTOHSCROLL, IDC_HOST, WS_EX_CLIENTEDGE);
    SendMessageW(host, EM_SETCUEBANNER, TRUE, (LPARAM)L"Found automatically");
    SendMessageW(host, EM_SETLIMITTEXT, 64, 0);

    AddControl(WC_BUTTONW, L"Video", BS_GROUPBOX, IDC_GROUP_VIDEO);
    AddControl(WC_STATICW, L"Resolution", SS_LEFT, IDC_RES_LABEL);
    AddControl(WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, IDC_RES);
    AddControl(WC_STATICW, L"Frame rate", SS_LEFT, IDC_FPS_LABEL);
    AddControl(WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, IDC_FPS);
    AddControl(WC_BUTTONW, L"Mirror (flip left to right)", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_MIRROR);
    AddControl(WC_BUTTONW, L"Upside down (phone mounted upside down)", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_ROTATE);

    AddControl(WC_BUTTONW, L"Background", BS_GROUPBOX, IDC_GROUP_BG);
    AddControl(WC_BUTTONW, L"Keep running when closed", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_BACKGROUND);
    AddControl(WC_BUTTONW, L"Start at login", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_LOGIN);
    AddControl(WC_BUTTONW, L"Start camera when app opens", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_AUTOSTART);

    for (const auto &m : kModes) SendMessageW(Item(IDC_MODE), CB_ADDSTRING, 0, (LPARAM)m.label);
    for (const auto &s : kSizes) SendMessageW(Item(IDC_RES), CB_ADDSTRING, 0, (LPARAM)s.label);
    for (int r : kRates) {
        wchar_t label[16];
        swprintf_s(label, L"%d fps", r);
        SendMessageW(Item(IDC_FPS), CB_ADDSTRING, 0, (LPARAM)label);
    }
    LoadControls();
}

void App::LoadControls() {
    auto select = [&](int id, const Choice *c, int n, const std::wstring &value, int def) {
        int sel = def;
        for (int i = 0; i < n; i++)
            if (value == c[i].value) sel = i;
        SendMessageW(Item(id), CB_SETCURSEL, sel, 0);
    };
    select(IDC_MODE, kModes, 3, settings_.mode, 0);
    select(IDC_RES, kSizes, 3, settings_.size, 1);
    int fps = 2;
    for (int i = 0; i < 3; i++)
        if (kRates[i] == settings_.fps) fps = i;
    SendMessageW(Item(IDC_FPS), CB_SETCURSEL, fps, 0);
    SetWindowTextW(Item(IDC_HOST), settings_.host.c_str());
    Button_SetCheck(Item(IDC_MIRROR), settings_.mirror);
    Button_SetCheck(Item(IDC_ROTATE), settings_.rotate180);
    Button_SetCheck(Item(IDC_BACKGROUND), settings_.run_in_background);
    Button_SetCheck(Item(IDC_LOGIN), settings_.start_at_login);
    Button_SetCheck(Item(IDC_AUTOSTART), settings_.start_on_open);
}

void App::CreateFonts() {
    if (font_) DeleteObject(font_);
    if (title_font_) DeleteObject(title_font_);
    if (small_font_) DeleteObject(small_font_);
    NONCLIENTMETRICSW ncm = { sizeof ncm };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, dpi_);
    font_ = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW lf = ncm.lfMessageFont;
    lf.lfHeight = -MulDiv(15, dpi_, 72);
    lf.lfWeight = FW_SEMIBOLD;
    title_font_ = CreateFontIndirectW(&lf);
    lf = ncm.lfMessageFont;
    lf.lfHeight = -MulDiv(9, dpi_, 72);
    small_font_ = CreateFontIndirectW(&lf);
    for (HWND c = GetWindow(hwnd_, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        SendMessageW(c, WM_SETFONT, (WPARAM)font_, FALSE);

    if (icon_big_) DestroyIcon(icon_big_);
    if (icon_small_) DestroyIcon(icon_small_);
    icon_big_ = MakeAppIcon(GetSystemMetricsForDpi(SM_CXICON, dpi_), false);
    icon_small_ = MakeAppIcon(GetSystemMetricsForDpi(SM_CXSMICON, dpi_), false);
    SendMessageW(hwnd_, WM_SETICON, ICON_BIG, (LPARAM)icon_big_);
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, (LPARAM)icon_small_);
}

/* Positions are in 96-DPI units, scaled to the window's DPI. */
void App::Layout() {
    struct Pos { int id, x, y, w, h; };
    const int L = 16, LW = 544, R = 576, RW = 288, IX = R + 12, IW = RW - 24;
    const Pos pos[] = {
        { IDC_PREVIEW, L, 16, LW, 306 },
        { IDC_START, L, 334, 110, 32 },
        { IDC_SWITCH, L + 118, 334, 150, 32 },
        { IDC_STATUS, L, 378, LW, 20 },
        { IDC_HINT, L, 402, LW, 20 },
        { IDC_SETUP, L, 426, LW, 40 },
        { IDC_GROUP_CONN, R, 10, RW, 132 },
        { IDC_MODE_LABEL, IX, 34, IW, 18 },
        { IDC_MODE, IX, 54, IW, 200 },
        { IDC_HOST_LABEL, IX, 86, IW, 18 },
        { IDC_HOST, IX, 106, IW, 24 },
        { IDC_GROUP_VIDEO, R, 152, RW, 188 },
        { IDC_RES_LABEL, IX, 176, IW, 18 },
        { IDC_RES, IX, 196, IW, 200 },
        { IDC_FPS_LABEL, IX, 228, IW, 18 },
        { IDC_FPS, IX, 248, IW, 200 },
        { IDC_MIRROR, IX, 284, IW, 22 },
        { IDC_ROTATE, IX, 308, IW, 22 },
        { IDC_GROUP_BG, R, 350, RW, 110 },
        { IDC_BACKGROUND, IX, 374, IW, 22 },
        { IDC_LOGIN, IX, 400, IW, 22 },
        { IDC_AUTOSTART, IX, 426, IW, 22 },
    };
    HDWP dwp = BeginDeferWindowPos((int)(sizeof pos / sizeof pos[0]));
    for (const auto &p : pos)
        dwp = DeferWindowPos(dwp, Item(p.id), nullptr, Px(p.x), Px(p.y), Px(p.w), Px(p.h), SWP_NOZORDER | SWP_NOACTIVATE);
    EndDeferWindowPos(dwp);
}

/* ---------------------------------------------------------------- camera */

void App::StartCamera() {
    if (client_.Running()) return;
    if (!dev_local_ && !CameraDllInstalled()) {
        error_ = L"The virtual camera isn't installed.";
        UpdateUi();
        if (IsWindowVisible(hwnd_))
            MessageBoxW(hwnd_,
                        L"The WebCamDroid virtual camera isn't installed on this PC.\n\n"
                        L"Run the WebCamDroid installer, or install.ps1 from the windows folder, then try again.",
                        L"WebCamDroid", MB_ICONWARNING);
        else Notify(L"WebCamDroid", L"The virtual camera isn't installed. Run the installer, then try again.");
        return;
    }
    ClientOptions o;
    o.mode = settings_.mode == L"usb" ? ConnectMode::Usb : settings_.mode == L"wifi" ? ConnectMode::Wifi : ConnectMode::Auto;
    char host[128] = "";
    WideCharToMultiByte(CP_UTF8, 0, settings_.host.c_str(), -1, host, sizeof host, nullptr, nullptr);
    o.host = o.mode == ConnectMode::Usb ? "" : host;
    if (swscanf_s(settings_.size.c_str(), L"%dx%d", &o.width, &o.height) != 2) o.width = 1280, o.height = 720;
    o.fps = settings_.fps;
    o.mirror = settings_.mirror;
    o.rotate180 = settings_.rotate180;
    o.dev_local = dev_local_;
    error_.clear();
    stats_.clear();
    via_.clear();
    status_.clear();
    frame_.clear();
    state_ = ClientState::Searching;
    if (!client_.Start(o)) error_ = L"Could not start the camera.";
    UpdateUi();
}

void App::StopCamera() {
    client_.Stop();
    frame_.clear();
    stats_.clear();
    UpdateUi();
}

void App::RestartIfRunning() {
    if (!client_.Running()) return;
    client_.Stop();
    StartCamera();
}

std::wstring App::StatusTitle() const {
    if (!client_.Running()) return L"Off";
    if (state_ == ClientState::Connected) return L"Live via " + via_.substr(0, via_.find(L' '));
    return L"Connecting…";
}

void App::WaitingText(std::wstring &title, std::wstring &hint) const {
    if (!client_.Running()) {
        title = L"Camera Is Off";
        hint = error_.empty() ? L"Open WebCamDroid on your phone, then press Start." : error_;
        return;
    }
    switch (state_) {
    case ClientState::WaitingUsb:
        title = L"Waiting for Your Phone on USB";
        hint = L"Connect the phone with a USB cable, enable USB debugging and allow this computer.";
        break;
    case ClientState::NoAdb:
        title = L"USB Needs adb";
        hint = L"Install Android platform-tools (winget install Google.PlatformTools), or use Wi‑Fi.";
        break;
    case ClientState::WaitingIp:
        title = L"Connecting to " + via_ + L"…";
        hint = L"Open WebCamDroid on your phone.";
        break;
    case ClientState::PhoneStopped:
        title = L"Stopped on the Phone";
        hint = L"WebCamDroid was stopped on the phone. Open it there to continue.";
        break;
    case ClientState::Disconnected:
        title = L"Phone Disconnected";
        hint = L"Reconnecting automatically. Video apps keep the camera open.";
        break;
    default:
        title = L"Looking for Your Phone…";
        hint = L"Open WebCamDroid on your phone. Plug it in with USB, or use the same Wi‑Fi network.";
    }
}

void App::UpdateUi() {
    bool running = client_.Running(), live = running && state_ == ClientState::Connected;
    SetWindowTextW(hwnd_, (L"WebCamDroid — " + StatusTitle()).c_str());
    SetWindowTextW(Item(IDC_START), running ? L"Stop" : L"Start");
    EnableWindow(Item(IDC_SWITCH), live);
    /* Changing the format would break the picture in apps already using the camera. */
    for (int id : { IDC_RES, IDC_FPS }) EnableWindow(Item(id), !running);
    EnableWindow(Item(IDC_HOST), settings_.mode != L"usb");
    SetWindowTextW(Item(IDC_STATUS), (error_.empty() ? status_ : error_).c_str());
    SetWindowTextW(Item(IDC_SETUP), dev_local_ || CameraDllInstalled() ? L""
                                                          : L"⚠ The virtual camera isn't installed yet. Run the "
                                                            L"installer (or windows\\install.ps1) as administrator.");
    InvalidateRect(preview_, nullptr, FALSE);
    UpdateTray();
}

/* ---------------------------------------------------------------- window */

void App::ShowWindowNow() {
    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void App::HideToTray() {
    ShowWindow(hwnd_, SW_HIDE);
    if (!settings_.background_hint_shown) {
        settings_.background_hint_shown = true;
        SaveSettings(settings_);
        Notify(L"WebCamDroid is still running",
               L"Use the camera icon in the notification area to open it again or to quit.");
    }
}

void App::Quit() {
    quitting_ = true;
    client_.Stop();
    DestroyWindow(hwnd_);
}

void App::AddTray() {
    if (!tray_off_) {
        int s = GetSystemMetricsForDpi(SM_CXSMICON, dpi_);
        tray_off_ = MakeAppIcon(s, false);
        tray_live_ = MakeAppIcon(s, true);
    }
    NOTIFYICONDATAW nid = { sizeof nid };
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = tray_off_;
    wcscpy_s(nid.szTip, L"WebCamDroid");
    tray_added_ = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    UpdateTray();
}

void App::UpdateTray() {
    if (!tray_added_) return;
    NOTIFYICONDATAW nid = { sizeof nid };
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.hIcon = client_.Running() && state_ == ClientState::Connected ? tray_live_ : tray_off_;
    swprintf_s(nid.szTip, L"WebCamDroid — %s", StatusTitle().c_str());
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void App::Notify(const wchar_t *title, const wchar_t *text) {
    if (!tray_added_) return;
    NOTIFYICONDATAW nid = { sizeof nid };
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
    wcscpy_s(nid.szInfoTitle, title);
    wcscpy_s(nid.szInfo, text);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void App::ShowTrayMenu() {
    bool running = client_.Running(), live = running && state_ == ClientState::Connected;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_SHOW, L"Show WebCamDroid");
    AppendMenuW(m, MF_STRING, IDM_TOGGLE, running ? L"Stop Camera" : L"Start Camera");
    AppendMenuW(m, MF_STRING | (live ? 0 : MF_GRAYED), IDM_SWITCH, L"Switch Camera");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"About WebCamDroid");
    AppendMenuW(m, MF_STRING, IDM_QUIT, L"Quit");
    SetMenuDefaultItem(m, IDM_SHOW, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);   /* so the menu closes when the user clicks elsewhere */
    TrackPopupMenuEx(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, hwnd_, nullptr);
    DestroyMenu(m);
}

void App::PaintPreview(HDC dc, const RECT &rc) {
    int w = rc.right, h = rc.bottom;
    bool live = client_.Running() && state_ == ClientState::Connected && !frame_.empty();
    HBRUSH bg = CreateSolidBrush(live ? RGB(0, 0, 0) : RGB(0x24, 0x24, 0x24));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);

    if (live) {
        /* Letterbox the frame into the preview, keeping its shape. */
        int dw = w, dh = (int)((int64_t)w * frame_h_ / frame_w_);
        if (dh > h) {
            dh = h;
            dw = (int)((int64_t)h * frame_w_ / frame_h_);
        }
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = frame_w_;
        bi.bmiHeader.biHeight = -frame_h_;   /* top-down */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, (w - dw) / 2, (h - dh) / 2, dw, dh, 0, 0, frame_w_, frame_h_, frame_.data(), &bi,
                      DIB_RGB_COLORS, SRCCOPY);
        if (!stats_.empty()) {
            HFONT old = (HFONT)SelectObject(dc, small_font_);
            RECT tr = { 0, 0, 0, 0 };
            DrawTextW(dc, stats_.c_str(), -1, &tr, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
            RECT pill = { Px(10), h - Px(10) - (tr.bottom + Px(8)), Px(10) + tr.right + Px(20), h - Px(10) };
            HBRUSH pb = CreateSolidBrush(RGB(0x20, 0x20, 0x20));
            HPEN pen = (HPEN)SelectObject(dc, GetStockObject(NULL_PEN));
            HBRUSH oldb = (HBRUSH)SelectObject(dc, pb);
            int r = pill.bottom - pill.top;
            RoundRect(dc, pill.left, pill.top, pill.right, pill.bottom, r, r);
            SelectObject(dc, oldb);
            SelectObject(dc, pen);
            DeleteObject(pb);
            SetTextColor(dc, RGB(255, 255, 255));
            DrawTextW(dc, stats_.c_str(), -1, &pill, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, old);
        }
        return;
    }

    std::wstring title, hint;
    WaitingText(title, hint);
    HFONT old = (HFONT)SelectObject(dc, title_font_);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT tr = { Px(24), 0, w - Px(24), 0 };
    DrawTextW(dc, title.c_str(), -1, &tr, DT_CALCRECT | DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, font_);
    RECT hr = { Px(40), 0, w - Px(40), 0 };
    DrawTextW(dc, hint.c_str(), -1, &hr, DT_CALCRECT | DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    int th = tr.bottom, hh = hr.bottom, gap = Px(10);
    int top = (h - th - gap - hh) / 2;
    tr = { Px(24), top, w - Px(24), top + th };
    hr = { Px(40), top + th + gap, w - Px(40), top + th + gap + hh };
    SelectObject(dc, title_font_);
    DrawTextW(dc, title.c_str(), -1, &tr, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, font_);
    SetTextColor(dc, RGB(0xc8, 0xc8, 0xc8));
    DrawTextW(dc, hint.c_str(), -1, &hr, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old);
}

LRESULT CALLBACK App::PreviewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT && g_app) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        /* Paint off screen to avoid flicker at 15 fps. */
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        g_app->PaintPreview(mem, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK App::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto *app = (App *)((CREATESTRUCTW *)lp)->lpCreateParams;
        app->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)app);
    }
    auto *app = (App *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    return app ? app->Handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT App::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == taskbar_created_ && taskbar_created_) {   /* Explorer restarted: the tray icon is gone */
        AddTray();
        return 0;
    }
    switch (msg) {
    case WM_CREATE: {
        dpi_ = GetDpiForWindow(hwnd_);
        client_.SetNotify(hwnd_);
        CreateControls();
        CreateFonts();
        /* Size the window so the client area fits the layout at this DPI. */
        RECT r = { 0, 0, Px(880), Px(476) };
        AdjustWindowRectExForDpi(&r, GetWindowLongW(hwnd_, GWL_STYLE), FALSE, 0, dpi_);
        SetWindowPos(hwnd_, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
        Layout();
        AddTray();
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        auto *r = (RECT *)lp;
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        CreateFonts();
        Layout();
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        if ((HWND)lp == Item(IDC_SETUP)) SetTextColor(dc, RGB(0xb0, 0x3a, 0x00));
        else if ((HWND)lp == Item(IDC_STATUS)) SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        return (LRESULT)bg_brush_;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        switch (id) {
        case IDC_START: ToggleCamera(); return 0;
        case IDC_SWITCH: client_.SwitchCamera(); return 0;
        case IDC_MODE:
            if (code == CBN_SELCHANGE) {
                int i = (int)SendMessageW(Item(IDC_MODE), CB_GETCURSEL, 0, 0);
                if (i >= 0 && i < 3) settings_.mode = kModes[i].value;
                SaveSettings(settings_);
                UpdateUi();
                RestartIfRunning();
            }
            return 0;
        case IDC_HOST:
            if (code == EN_KILLFOCUS) {
                wchar_t buf[80];
                GetWindowTextW(Item(IDC_HOST), buf, 80);
                std::wstring host(buf);
                while (!host.empty() && iswspace(host.back())) host.pop_back();
                while (!host.empty() && iswspace(host.front())) host.erase(0, 1);
                if (host != settings_.host) {
                    settings_.host = host;
                    SaveSettings(settings_);
                    RestartIfRunning();
                }
            }
            return 0;
        case IDC_RES:
        case IDC_FPS:
            if (code == CBN_SELCHANGE) {
                int s = (int)SendMessageW(Item(IDC_RES), CB_GETCURSEL, 0, 0);
                int f = (int)SendMessageW(Item(IDC_FPS), CB_GETCURSEL, 0, 0);
                if (s >= 0 && s < 3) settings_.size = kSizes[s].value;
                if (f >= 0 && f < 3) settings_.fps = kRates[f];
                SaveSettings(settings_);
            }
            return 0;
        case IDC_MIRROR:
        case IDC_ROTATE:
            settings_.mirror = Button_GetCheck(Item(IDC_MIRROR)) == BST_CHECKED;
            settings_.rotate180 = Button_GetCheck(Item(IDC_ROTATE)) == BST_CHECKED;
            client_.SetMirror(settings_.mirror);   /* applies live, without disturbing a call */
            client_.SetRotate180(settings_.rotate180);
            SaveSettings(settings_);
            return 0;
        case IDC_BACKGROUND:
            settings_.run_in_background = Button_GetCheck(Item(IDC_BACKGROUND)) == BST_CHECKED;
            SaveSettings(settings_);
            return 0;
        case IDC_AUTOSTART:
            settings_.start_on_open = Button_GetCheck(Item(IDC_AUTOSTART)) == BST_CHECKED;
            SaveSettings(settings_);
            return 0;
        case IDC_LOGIN: {
            bool on = Button_GetCheck(Item(IDC_LOGIN)) == BST_CHECKED;
            if (!SetStartAtLogin(on)) {
                Button_SetCheck(Item(IDC_LOGIN), !on);
                MessageBoxW(hwnd_, L"Could not change the login item.", L"WebCamDroid", MB_ICONWARNING);
            }
            settings_.start_at_login = Button_GetCheck(Item(IDC_LOGIN)) == BST_CHECKED;
            return 0;
        }
        case IDM_SHOW: ShowWindowNow(); return 0;
        case IDM_TOGGLE: ToggleCamera(); return 0;
        case IDM_SWITCH: client_.SwitchCamera(); return 0;
        case IDM_ABOUT:
            MessageBoxW(IsWindowVisible(hwnd_) ? hwnd_ : nullptr,
                        L"WebCamDroid " WCD_VERSION_WSTR L"\n\nUse your Android phone as a webcam over USB or Wi‑Fi.\n\n"
                        L"MIT License. https://github.com/ShanukJ/web-cam-droid",
                        L"About WebCamDroid", MB_ICONINFORMATION);
            return 0;
        case IDM_QUIT: Quit(); return 0;
        }
        break;
    }
    case WM_TRAY:
        switch (LOWORD(lp)) {
        case NIN_SELECT:
        case NIN_KEYSELECT: ShowWindowNow(); return 0;
        case WM_CONTEXTMENU: ShowTrayMenu(); return 0;
        }
        return 0;
    case WM_SHOW_INSTANCE: ShowWindowNow(); return 0;

    case WM_CLIENT_STATE: {
        std::unique_ptr<std::wstring> detail((std::wstring *)lp);
        if (!client_.Running()) return 0;   /* stale: posted before the last Stop() */
        state_ = (ClientState)wp;
        if (state_ == ClientState::Connected) via_ = *detail;
        else if (state_ == ClientState::WaitingIp) via_ = *detail;
        if (state_ != ClientState::Connected) {
            frame_.clear();
            stats_.clear();
        }
        UpdateUi();
        return 0;
    }
    case WM_CLIENT_LOG: {
        std::unique_ptr<std::wstring> text((std::wstring *)lp);
        if (!client_.Running()) return 0;
        status_ = *text;
        SetWindowTextW(Item(IDC_STATUS), status_.c_str());
        return 0;
    }
    case WM_CLIENT_STATS: {
        std::unique_ptr<ClientStats> st((ClientStats *)lp);
        if (!client_.Running()) return 0;
        wchar_t buf[96];
        swprintf_s(buf, L"%.0f fps · %.1f Mbit/s · %d×%d", st->fps, st->mbps, st->width, st->height);
        stats_ = buf;
        return 0;
    }
    case WM_CLIENT_PREVIEW:
        if (client_.Running() && client_.TakePreview(frame_, frame_w_, frame_h_) && IsWindowVisible(hwnd_))
            InvalidateRect(preview_, nullptr, FALSE);
        return 0;
    case WM_CLIENT_EXITED: {
        std::unique_ptr<std::wstring> reason((std::wstring *)lp);
        if (wp && !reason->empty()) {
            client_.Stop();
            error_ = *reason;
            if (!IsWindowVisible(hwnd_)) Notify(L"WebCamDroid camera stopped", error_.c_str());
            frame_.clear();
            UpdateUi();
        }
        return 0;
    }

    case WM_CLOSE:
        if (settings_.run_in_background && tray_added_ && !quitting_) HideToTray();
        else Quit();
        return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION:   /* logoff, shutdown, or an installer upgrading us (Restart Manager) */
        if (wp) Quit();
        return 0;
    case WM_DESTROY:
        if (tray_added_) {
            NOTIFYICONDATAW nid = { sizeof nid };
            nid.hWnd = hwnd_;
            nid.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &nid);
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

int App::Loop() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == 'Q' && GetKeyState(VK_CONTROL) < 0) {
            Quit();
            continue;
        }
        if (IsDialogMessageW(hwnd_, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdline, int) {
    bool background = wcsstr(cmdline, L"--background") != nullptr;
    bool dev_local = wcsstr(cmdline, L"--dev-local") != nullptr;

    /* One instance: a second launch just shows the running one. */
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\WebCamDroid.App");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!background) {
            HWND other = FindWindowW(kWindowClass, nullptr);
            if (other) {
                DWORD pid;
                GetWindowThreadProcessId(other, &pid);
                AllowSetForegroundWindow(pid);
                PostMessageW(other, WM_SHOW_INSTANCE, 0, 0);
            }
        }
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    ULONG_PTR gdiplus;
    Gdiplus::GdiplusStartupInput gsi;
    Gdiplus::GdiplusStartup(&gdiplus, &gsi, nullptr);

    int code = 1;
    {
        App app(inst, background, dev_local);
        g_app = &app;
        if (app.Create()) code = app.Loop();
        g_app = nullptr;
    }

    Gdiplus::GdiplusShutdown(gdiplus);
    WSACleanup();
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return code;
}
