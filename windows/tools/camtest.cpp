/*
 * camtest: opens the WebCamDroid camera the way video apps do and reports
 * what arrives. For development and CI-free checks on a real PC; not shipped.
 *
 *   camtest mf [seconds] [out.bmp]      Media Foundation device "WebCamDroid" (Windows 11)
 *   camtest dshow [seconds] [out.bmp] [dll]  the DirectShow filter (registered, or loaded from dll)
 *   camtest list                        cameras visible to Media Foundation and DirectShow
 */
#include <windows.h>
#include <dshow.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <cstdio>
#include <string>
#include <vector>

#include "../common/ids.h"

using Microsoft::WRL::ComPtr;

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

/* SampleGrabber is deprecated and qedit.h left the SDK, but qedit.dll still ships. */
MIDL_INTERFACE("0579154A-2B53-4994-B0D0-E773148EFF85")
ISampleGrabberCB : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SampleCB(double time, IMediaSample *sample) = 0;
    virtual HRESULT STDMETHODCALLTYPE BufferCB(double time, BYTE *buf, long len) = 0;
};
MIDL_INTERFACE("6B652FFF-11FE-4fce-92AD-0266B5D7C78F")
ISampleGrabber : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *, long *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB *, long) = 0;
};
static const CLSID CLSID_SampleGrabber = { 0xC1F400A0, 0x3F08, 0x11d3, { 0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37 } };
static const CLSID CLSID_NullRenderer = { 0xC1F400A4, 0x3F08, 0x11d3, { 0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37 } };

#define CHECK(expr)                                                                     \
    do {                                                                                \
        HRESULT hr_ = (expr);                                                           \
        if (FAILED(hr_)) {                                                              \
            fprintf(stderr, "%s failed: 0x%08lx (line %d)\n", #expr, hr_, __LINE__);   \
            return 1;                                                                   \
        }                                                                               \
    } while (0)

static bool WriteBmp(const char *path, const std::vector<uint8_t> &bgra, int w, int h) {
    FILE *f = nullptr;
    if (fopen_s(&f, path, "wb") || !f) return false;
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    ih.biSize = sizeof ih;
    ih.biWidth = w;
    ih.biHeight = -h;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biSizeImage = (DWORD)(w * h * 4);
    fh.bfType = 0x4d42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
    fwrite(bgra.data(), 1, bgra.size(), f);
    return fclose(f) == 0;
}

static void Yuy2ToBgra(const uint8_t *src, int w, int h, std::vector<uint8_t> &out) {
    out.resize((size_t)w * h * 4);
    uint8_t *o = out.data();
    for (int i = 0; i < w * h; i++) {
        const uint8_t *px = src + (i & ~1) * 2;
        int c = ((i & 1) ? px[2] : px[0]) - 16, d = px[1] - 128, e = px[3] - 128;
        int r = (298 * c + 409 * e + 128) >> 8, g = (298 * c - 100 * d - 208 * e + 128) >> 8, b = (298 * c + 516 * d + 128) >> 8;
        *o++ = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
        *o++ = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
        *o++ = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
        *o++ = 255;
    }
}

static double AvgLuma(const std::vector<uint8_t> &bgra) {
    double sum = 0;
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) sum += 0.114 * bgra[i] + 0.587 * bgra[i + 1] + 0.299 * bgra[i + 2];
    return bgra.empty() ? 0 : sum / (bgra.size() / 4);
}

static int List() {
    ComPtr<IMFAttributes> attrs;
    CHECK(MFCreateAttributes(&attrs, 1));
    CHECK(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID));
    IMFActivate **devs = nullptr;
    UINT32 n = 0;
    CHECK(MFEnumDeviceSources(attrs.Get(), &devs, &n));
    printf("Media Foundation cameras:\n");
    for (UINT32 i = 0; i < n; i++) {
        WCHAR *name = nullptr;
        UINT32 len;
        if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len))) {
            printf("  %ls\n", name);
            CoTaskMemFree(name);
        }
        devs[i]->Release();
    }
    CoTaskMemFree(devs);

    printf("DirectShow video capture sources:\n");
    ComPtr<ICreateDevEnum> de;
    CHECK(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&de)));
    ComPtr<IEnumMoniker> em;
    if (de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) == S_OK) {
        ComPtr<IMoniker> m;
        while (em->Next(1, &m, nullptr) == S_OK) {
            ComPtr<IPropertyBag> bag;
            VARIANT v;
            VariantInit(&v);
            if (SUCCEEDED(m->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag))) &&
                SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr)))
                printf("  %ls\n", v.bstrVal);
            VariantClear(&v);
            m.Reset();
        }
    }
    return 0;
}

static int TestMF(double seconds, const char *bmp) {
    ComPtr<IMFAttributes> attrs;
    CHECK(MFCreateAttributes(&attrs, 1));
    CHECK(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID));
    IMFActivate **devs = nullptr;
    UINT32 n = 0;
    CHECK(MFEnumDeviceSources(attrs.Get(), &devs, &n));
    ComPtr<IMFActivate> dev;
    for (UINT32 i = 0; i < n; i++) {
        WCHAR *name = nullptr;
        UINT32 len;
        if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len))) {
            if (!dev && wcscmp(name, WCD_CAMERA_NAME) == 0) dev = devs[i];
            CoTaskMemFree(name);
        }
        devs[i]->Release();
    }
    CoTaskMemFree(devs);
    if (!dev) {
        fprintf(stderr, "No Media Foundation camera named WebCamDroid (is the app's camera started?)\n");
        return 1;
    }
    ComPtr<IMFMediaSource> source;
    CHECK(dev->ActivateObject(IID_PPV_ARGS(&source)));

    ComPtr<IMFAttributes> ra;
    CHECK(MFCreateAttributes(&ra, 1));
    CHECK(ra->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE));
    ComPtr<IMFSourceReader> reader;
    CHECK(MFCreateSourceReaderFromMediaSource(source.Get(), ra.Get(), &reader));

    printf("Native types:\n");
    for (DWORD i = 0;; i++) {
        ComPtr<IMFMediaType> t;
        if (FAILED(reader->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &t))) break;
        UINT32 w, h, num, den;
        MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &num, &den);
        printf("  %ux%u @ %u/%u\n", w, h, num, den);
    }
    ComPtr<IMFMediaType> out;
    CHECK(MFCreateMediaType(&out));
    CHECK(out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    CHECK(out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32));
    CHECK(reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, out.Get()));
    ComPtr<IMFMediaType> cur;
    CHECK(reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur));
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h);
    printf("Reading %ux%u RGB32 for %.0f s...\n", w, h, seconds);

    ULONGLONG start = GetTickCount64();
    int frames = 0;
    LONGLONG first_ts = -1, last_ts = 0;
    std::vector<uint8_t> last;
    while (GetTickCount64() - start < seconds * 1000) {
        DWORD stream, flags;
        LONGLONG ts;
        ComPtr<IMFSample> sample;
        CHECK(reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &ts, &sample));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        if (first_ts < 0) first_ts = ts;
        last_ts = ts;
        frames++;
        ComPtr<IMFMediaBuffer> buf;
        CHECK(sample->ConvertToContiguousBuffer(&buf));
        BYTE *p;
        DWORD len;
        CHECK(buf->Lock(&p, nullptr, &len));
        if (len >= w * h * 4) last.assign(p, p + (size_t)w * h * 4);
        buf->Unlock();
    }
    double span = (last_ts - first_ts) / 1e7;
    printf("Got %d frames, %.1f fps (by timestamps), average luma %.0f\n", frames,
           frames > 1 && span > 0 ? (frames - 1) / span : 0.0, AvgLuma(last));
    source->Shutdown();
    if (bmp && !last.empty()) printf(WriteBmp(bmp, last, (int)w, (int)h) ? "Saved %s\n" : "Could not write %s\n", bmp);
    return frames > 0 ? 0 : 1;
}

class Grabber : public ISampleGrabberCB {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IUnknown || riid == __uuidof(ISampleGrabberCB)) {
            *ppv = this;
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP SampleCB(double, IMediaSample *) override { return E_NOTIMPL; }
    STDMETHODIMP BufferCB(double, BYTE *buf, long len) override {
        frames++;
        last.assign(buf, buf + len);
        return S_OK;
    }
    volatile LONG frames = 0;
    std::vector<uint8_t> last;
};

/* The registered filter, or with dll set, the one in that file (no registration needed). */
static HRESULT CreateFilter(const char *dll, IBaseFilter **out) {
    if (!dll) return CoCreateInstance(CLSID_WcdFilter, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(out));
    HMODULE m = LoadLibraryA(dll);
    if (!m) return HRESULT_FROM_WIN32(GetLastError());
    typedef HRESULT(STDAPICALLTYPE * GetClassObjectFn)(REFCLSID, REFIID, void **);
    auto get = (GetClassObjectFn)GetProcAddress(m, "DllGetClassObject");
    if (!get) return E_NOINTERFACE;
    ComPtr<IClassFactory> cf;
    HRESULT hr = get(CLSID_WcdFilter, IID_PPV_ARGS(&cf));
    return FAILED(hr) ? hr : cf->CreateInstance(nullptr, IID_PPV_ARGS(out));
}

static int TestDShow(double seconds, const char *bmp, const char *dll) {
    ComPtr<IGraphBuilder> graph;
    CHECK(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph)));
    ComPtr<IBaseFilter> cam, grab, null;
    CHECK(CreateFilter(dll, &cam));
    CHECK(CoCreateInstance(CLSID_SampleGrabber, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&grab)));
    CHECK(CoCreateInstance(CLSID_NullRenderer, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&null)));
    CHECK(graph->AddFilter(cam.Get(), L"WebCamDroid"));
    CHECK(graph->AddFilter(grab.Get(), L"Grabber"));
    CHECK(graph->AddFilter(null.Get(), L"Null"));

    ComPtr<ISampleGrabber> sg;
    CHECK(grab.As(&sg));
    AM_MEDIA_TYPE mt = {};
    mt.majortype = MEDIATYPE_Video;
    mt.subtype = MEDIASUBTYPE_YUY2;
    CHECK(sg->SetMediaType(&mt));
    Grabber cb;
    CHECK(sg->SetBufferSamples(FALSE));
    CHECK(sg->SetCallback(&cb, 1));

    ComPtr<ICaptureGraphBuilder2> cgb;
    CHECK(CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&cgb)));
    CHECK(cgb->SetFiltergraph(graph.Get()));
    ComPtr<IAMStreamConfig> cfg;
    CHECK(cgb->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, cam.Get(), IID_PPV_ARGS(&cfg)));
    int count, size;
    CHECK(cfg->GetNumberOfCapabilities(&count, &size));
    printf("Capabilities: %d\n", count);
    CHECK(cgb->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, cam.Get(), grab.Get(), null.Get()));

    AM_MEDIA_TYPE conn = {};
    CHECK(sg->GetConnectedMediaType(&conn));
    auto *vih = (VIDEOINFOHEADER *)conn.pbFormat;
    int w = vih->bmiHeader.biWidth, h = abs(vih->bmiHeader.biHeight);
    printf("Connected %dx%d at %.1f fps\n", w, h, 1e7 / vih->AvgTimePerFrame);
    CoTaskMemFree(conn.pbFormat);

    ComPtr<IMediaControl> ctl;
    CHECK(graph.As(&ctl));
    CHECK(ctl->Run());
    Sleep((DWORD)(seconds * 1000));
    ctl->Stop();
    std::vector<uint8_t> bgra;
    if (cb.last.size() >= (size_t)w * h * 2) Yuy2ToBgra(cb.last.data(), w, h, bgra);
    printf("Got %ld frames, %.1f fps, average luma %.0f\n", cb.frames, cb.frames / seconds, AvgLuma(bgra));
    if (bmp && !bgra.empty()) printf(WriteBmp(bmp, bgra, w, h) ? "Saved %s\n" : "Could not write %s\n", bmp);
    return cb.frames > 0 ? 0 : 1;
}

/* Prints where a crash happened (module + offset), to look up in the .map/.pdb. */
static LONG WINAPI OnCrash(EXCEPTION_POINTERS *e) {
    void *addr = e->ExceptionRecord->ExceptionAddress;
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &m))
        GetModuleFileNameA(m, name, MAX_PATH);
    fprintf(stderr, "crash 0x%08lx at %s+0x%llx (thread %lu)\n", e->ExceptionRecord->ExceptionCode, name,
            (unsigned long long)((uint8_t *)addr - (uint8_t *)m), GetCurrentThreadId());
    fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

int main(int argc, char **argv) {
    SetUnhandledExceptionFilter(OnCrash);
    if (argc < 2) {
        fprintf(stderr, "usage: camtest list | mf [seconds] [out.bmp] | dshow [seconds] [out.bmp]\n");
        return 2;
    }
    double seconds = argc > 2 ? atof(argv[2]) : 3;
    const char *bmp = argc > 3 ? argv[3] : nullptr;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    int r = !strcmp(argv[1], "list") ? List() : !strcmp(argv[1], "mf") ? TestMF(seconds, bmp)
          : !strcmp(argv[1], "dshow") ? TestDShow(seconds, bmp, argc > 4 ? argv[4] : nullptr) : 2;
    MFShutdown();
    CoUninitialize();
    return r;
}
