/* COM class IDs of the virtual camera DLL, shared with the app. */
#ifndef WCD_IDS_H
#define WCD_IDS_H

#include <guiddef.h>

#define WCD_CAMERA_NAME L"WebCamDroid"

/* Media Foundation virtual camera source (Windows 11). Its IMFActivate is what Frame Server creates. */
#define WCD_CLSID_MEDIA_SOURCE_STR L"{E55E94FE-5B01-44E8-B926-A43F6765BD8C}"
static const GUID CLSID_WcdMediaSource =
    { 0xe55e94fe, 0x5b01, 0x44e8, { 0xb9, 0x26, 0xa4, 0x3f, 0x67, 0x65, 0xbd, 0x8c } };

/* DirectShow capture filter (Windows 10). */
#define WCD_CLSID_FILTER_STR L"{C6DEC2D1-944D-41EB-A01D-A0F8C713A75F}"
static const GUID CLSID_WcdFilter =
    { 0xc6dec2d1, 0x944d, 0x41eb, { 0xa0, 0x1d, 0xa0, 0xf8, 0xc7, 0x13, 0xa7, 0x5f } };

/* Windows 11 (build 22000) added MFCreateVirtualCamera. */
#define WCD_WIN11_BUILD 22000

#endif
