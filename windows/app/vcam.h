/* Registering the Windows 11 virtual camera, and checks for the installed camera DLL. */
#pragma once

#include <windows.h>

#include <string>

struct IMFVirtualCamera;

/* Windows 11 or newer: the Media Foundation virtual camera API exists. */
bool UseMediaFoundationCamera();

/* The camera DLL is registered (the installer did its job). */
bool CameraDllInstalled();

/* A Media Foundation virtual camera that exists while this object is started. */
class VirtualCamera {
public:
    ~VirtualCamera() { Stop(); }
    HRESULT Start();
    void Stop();

private:
    IMFVirtualCamera *cam_ = nullptr;
};

/* Readable text for an HRESULT, for status messages. */
std::wstring ErrorText(HRESULT hr);
