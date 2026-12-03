/*
 * WebCamDroid virtual camera DLL: COM entry points and registration.
 *
 *   Windows 11: CLSID_WcdMediaSource is a Media Foundation media source. The
 *               app calls MFCreateVirtualCamera with this CLSID and Windows'
 *               Frame Server service loads this DLL to run it.
 *   Windows 10: CLSID_WcdFilter is a DirectShow capture filter, registered
 *               under "Video Capture Sources" so video apps load it.
 *
 * regsvr32 (as administrator) registers it; the installer does that.
 */
#include "module.h"

#include <new>
#include <string>

#include "../common/ids.h"

HMODULE g_module;
volatile LONG g_objects;

DWORD WindowsBuild() {
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW *);
    static DWORD build;
    if (!build) {
        OSVERSIONINFOW v = { sizeof v };
        auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        build = fn && fn(&v) == 0 ? v.dwBuildNumber : 1;
    }
    return build;
}

namespace {

class ClassFactory : public IClassFactory, ModuleObject {
public:
    explicit ClassFactory(const CLSID &clsid) : clsid_(clsid) {}

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }

    STDMETHODIMP CreateInstance(IUnknown *outer, REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        if (clsid_ == CLSID_WcdMediaSource) return CreateMediaSourceActivate(riid, ppv);
        if (clsid_ == CLSID_WcdFilter) return CreateCaptureFilter(riid, ppv);
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_objects);
        else InterlockedDecrement(&g_objects);
        return S_OK;
    }

private:
    LONG ref_ = 1;
    CLSID clsid_;
};

HRESULT SetValue(HKEY key, const wchar_t *name, const wchar_t *value) {
    return HRESULT_FROM_WIN32(RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value,
                                             (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))));
}

/* HKLM\Software\Classes\CLSID\{clsid}\InprocServer32 = this DLL. Frame Server runs as
   LocalService, so a per-user (HKCU) registration would not be visible to it. */
HRESULT RegisterClass(const wchar_t *clsid, const wchar_t *name) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(g_module, path, MAX_PATH);
    if (!n || n == MAX_PATH) return E_FAIL;
    std::wstring keyPath = std::wstring(L"Software\\Classes\\CLSID\\") + clsid;
    HKEY key, server;
    LONG r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, keyPath.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (r) return HRESULT_FROM_WIN32(r);
    HRESULT hr = SetValue(key, nullptr, name);
    r = RegCreateKeyExW(key, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &server, nullptr);
    if (!r) {
        if (SUCCEEDED(hr)) hr = SetValue(server, nullptr, path);
        if (SUCCEEDED(hr)) hr = SetValue(server, L"ThreadingModel", L"Both");
        RegCloseKey(server);
    } else if (SUCCEEDED(hr)) {
        hr = HRESULT_FROM_WIN32(r);
    }
    RegCloseKey(key);
    return hr;
}

void UnregisterClass(const wchar_t *clsid) {
    std::wstring keyPath = std::wstring(L"Software\\Classes\\CLSID\\") + clsid;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, keyPath.c_str());
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid != CLSID_WcdMediaSource && rclsid != CLSID_WcdFilter) return CLASS_E_CLASSNOTAVAILABLE;
    auto *factory = new (std::nothrow) ClassFactory(rclsid);
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow() { return g_objects == 0 ? S_OK : S_FALSE; }

STDAPI DllRegisterServer() {
    HRESULT hr = RegisterClass(WCD_CLSID_MEDIA_SOURCE_STR, WCD_CAMERA_NAME L" Media Source");
    if (SUCCEEDED(hr)) hr = RegisterClass(WCD_CLSID_FILTER_STR, WCD_CAMERA_NAME);
    /* On Windows 11 the Media Foundation camera also reaches DirectShow apps, so listing the
       filter too would show two cameras named WebCamDroid. */
    if (SUCCEEDED(hr)) hr = RegisterCaptureFilter(WindowsBuild() < WCD_WIN11_BUILD);
    if (FAILED(hr)) {
        RegisterCaptureFilter(false);
        UnregisterClass(WCD_CLSID_FILTER_STR);
        UnregisterClass(WCD_CLSID_MEDIA_SOURCE_STR);
    }
    return hr;
}

STDAPI DllUnregisterServer() {
    RegisterCaptureFilter(false);
    UnregisterClass(WCD_CLSID_FILTER_STR);
    UnregisterClass(WCD_CLSID_MEDIA_SOURCE_STR);
    return S_OK;
}
