#include "vcam.h"

#include <mfapi.h>
#include <mfvirtualcamera.h>

#include "../common/ids.h"

namespace {

DWORD WindowsBuild() {
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW *);
    OSVERSIONINFOW v = { sizeof v };
    auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    return fn && fn(&v) == 0 ? v.dwBuildNumber : 0;
}

typedef HRESULT(WINAPI *CreateVirtualCameraFn)(MFVirtualCameraType, MFVirtualCameraLifetime, MFVirtualCameraAccess,
                                               LPCWSTR, LPCWSTR, const GUID *, ULONG, IMFVirtualCamera **);

/* Loaded at run time so the app still starts on Windows 10, which lacks the export. */
CreateVirtualCameraFn CreateFn() {
    static CreateVirtualCameraFn fn = [] {
        HMODULE m = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return m ? (CreateVirtualCameraFn)GetProcAddress(m, "MFCreateVirtualCamera") : nullptr;
    }();
    return fn;
}

} // namespace

bool UseMediaFoundationCamera() { return WindowsBuild() >= WCD_WIN11_BUILD && CreateFn(); }

bool CameraDllInstalled() {
    HKEY key;
    const wchar_t *path = L"Software\\Classes\\CLSID\\" WCD_CLSID_MEDIA_SOURCE_STR L"\\InprocServer32";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ | KEY_WOW64_64KEY, &key)) return false;
    wchar_t dll[MAX_PATH];
    DWORD size = sizeof dll, type = 0;
    LONG r = RegQueryValueExW(key, nullptr, nullptr, &type, (BYTE *)dll, &size);
    RegCloseKey(key);
    if (r || type != REG_SZ || size < sizeof(wchar_t)) return false;
    dll[MAX_PATH - 1] = 0;
    return GetFileAttributesW(dll) != INVALID_FILE_ATTRIBUTES;
}

HRESULT VirtualCamera::Start() {
    if (cam_) return S_OK;
    auto create = CreateFn();
    if (!create) return E_NOTIMPL;
    /* Session lifetime: the camera exists while the app streams, like the Linux client's
       device, and disappears from video apps when it stops. Per-user, so no admin rights. */
    HRESULT hr = create(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
                        MFVirtualCameraAccess_CurrentUser, WCD_CAMERA_NAME, WCD_CLSID_MEDIA_SOURCE_STR, nullptr, 0,
                        &cam_);
    if (FAILED(hr)) return hr;
    hr = cam_->Start(nullptr);
    if (FAILED(hr)) Stop();
    return hr;
}

void VirtualCamera::Stop() {
    if (!cam_) return;
    cam_->Remove();
    cam_->Shutdown();
    cam_->Release();
    cam_ = nullptr;
}

std::wstring ErrorText(HRESULT hr) {
    wchar_t *msg = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, (DWORD)hr, 0, (LPWSTR)&msg, 0, nullptr);
    std::wstring s;
    if (n && msg) {
        s.assign(msg, n);
        while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.'))
            s.pop_back();
    }
    if (msg) LocalFree(msg);
    wchar_t code[16];
    swprintf_s(code, L"0x%08X", (unsigned)hr);
    return s.empty() ? std::wstring(L"error ") + code : s + L" (" + code + L")";
}
