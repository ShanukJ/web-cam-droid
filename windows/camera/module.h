#pragma once

#include <windows.h>
#include <unknwn.h>

extern HMODULE g_module;
extern volatile LONG g_objects;   /* live COM objects and server locks, for DllCanUnloadNow */

/* Counts one live object for the lifetime of the derived class. */
struct ModuleObject {
    ModuleObject() { InterlockedIncrement(&g_objects); }
    ~ModuleObject() { InterlockedDecrement(&g_objects); }
};

/* Factories implemented in mfsource.cpp and dshow.cpp; both return an object with one reference. */
HRESULT CreateMediaSourceActivate(REFIID riid, void **ppv);
HRESULT CreateCaptureFilter(REFIID riid, void **ppv);

/* DirectShow device registration (dshow.cpp). */
HRESULT RegisterCaptureFilter(bool enable);

/* Windows build number, read with RtlGetVersion (GetVersionEx lies to unmanifested DLL hosts). */
DWORD WindowsBuild();
