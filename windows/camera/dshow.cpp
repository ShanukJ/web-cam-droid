/*
 * DirectShow capture filter (Windows 10).
 *
 * Registered under "Video Capture Sources", so DirectShow video apps (Zoom,
 * Skype, OBS, Chrome, ...) list a camera named WebCamDroid and load this DLL
 * into their own process. It has one output pin offering YUY2 and NV12 in the
 * same sizes as the Media Foundation source, and a thread that pushes the app's
 * newest frame (read from the Local\ section) at the negotiated frame rate.
 *
 * Written against the raw DirectShow interfaces so it needs nothing beyond
 * the Windows SDK (no DirectShow base classes).
 */
#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>

#include <mutex>
#include <new>
#include <vector>

#include "../common/ids.h"
#include "module.h"
#include "reader.h"

namespace {

const wchar_t kPinName[] = L"Capture";
const REFERENCE_TIME kSecond = 10000000;
const REFERENCE_TIME kDefaultInterval = kSecond / 30;

struct Format { const GUID *subtype; DWORD fourcc; WORD bits; int width, height; };
/* YUY2 first: every DirectShow renderer and app handles it. */
const Format kFormats[] = {
    { &MEDIASUBTYPE_YUY2, MAKEFOURCC('Y', 'U', 'Y', '2'), 16, 1280, 720 },
    { &MEDIASUBTYPE_YUY2, MAKEFOURCC('Y', 'U', 'Y', '2'), 16, 1920, 1080 },
    { &MEDIASUBTYPE_YUY2, MAKEFOURCC('Y', 'U', 'Y', '2'), 16, 640, 480 },
    { &MEDIASUBTYPE_NV12, MAKEFOURCC('N', 'V', '1', '2'), 12, 1280, 720 },
    { &MEDIASUBTYPE_NV12, MAKEFOURCC('N', 'V', '1', '2'), 12, 1920, 1080 },
    { &MEDIASUBTYPE_NV12, MAKEFOURCC('N', 'V', '1', '2'), 12, 640, 480 },
};
const int kFormatCount = (int)(sizeof kFormats / sizeof kFormats[0]);

/* ---------- AM_MEDIA_TYPE helpers ---------- */

void FreeMediaType(AM_MEDIA_TYPE &mt) {
    if (mt.cbFormat) CoTaskMemFree(mt.pbFormat);
    if (mt.pUnk) mt.pUnk->Release();
    mt.cbFormat = 0;
    mt.pbFormat = nullptr;
    mt.pUnk = nullptr;
}

void DeleteMediaType(AM_MEDIA_TYPE *mt) {
    if (!mt) return;
    FreeMediaType(*mt);
    CoTaskMemFree(mt);
}

HRESULT CopyMediaType(AM_MEDIA_TYPE *dst, const AM_MEDIA_TYPE *src) {
    *dst = *src;
    if (src->cbFormat) {
        dst->pbFormat = (BYTE *)CoTaskMemAlloc(src->cbFormat);
        if (!dst->pbFormat) {
            dst->cbFormat = 0;
            return E_OUTOFMEMORY;
        }
        memcpy(dst->pbFormat, src->pbFormat, src->cbFormat);
    }
    if (dst->pUnk) dst->pUnk->AddRef();
    return S_OK;
}

AM_MEDIA_TYPE *CreateMediaType(const AM_MEDIA_TYPE *src) {
    auto *mt = (AM_MEDIA_TYPE *)CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE));
    if (mt && FAILED(CopyMediaType(mt, src))) {
        CoTaskMemFree(mt);
        mt = nullptr;
    }
    return mt;
}

HRESULT BuildMediaType(AM_MEDIA_TYPE *mt, const Format &f, REFERENCE_TIME interval) {
    ZeroMemory(mt, sizeof *mt);
    auto *vih = (VIDEOINFOHEADER *)CoTaskMemAlloc(sizeof(VIDEOINFOHEADER));
    if (!vih) return E_OUTOFMEMORY;
    ZeroMemory(vih, sizeof *vih);
    DWORD size = (DWORD)f.width * f.height * f.bits / 8;
    vih->AvgTimePerFrame = interval;
    vih->dwBitRate = (DWORD)((ULONGLONG)size * 8 * kSecond / interval);
    vih->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    vih->bmiHeader.biWidth = f.width;
    vih->bmiHeader.biHeight = f.height;
    vih->bmiHeader.biPlanes = 1;
    vih->bmiHeader.biBitCount = f.bits;
    vih->bmiHeader.biCompression = f.fourcc;
    vih->bmiHeader.biSizeImage = size;
    mt->majortype = MEDIATYPE_Video;
    mt->subtype = *f.subtype;
    mt->bFixedSizeSamples = TRUE;
    mt->bTemporalCompression = FALSE;
    mt->lSampleSize = size;
    mt->formattype = FORMAT_VideoInfo;
    mt->cbFormat = sizeof(VIDEOINFOHEADER);
    mt->pbFormat = (BYTE *)vih;
    return S_OK;
}

/* What a media type asks us to produce, if we can. */
struct Layout {
    bool nv12;
    int width, height;      /* visible picture */
    int stride;             /* bytes per row of the luma (or packed YUY2) plane */
    DWORD size;             /* bytes per frame */
    REFERENCE_TIME interval;
};

bool ParseMediaType(const AM_MEDIA_TYPE *mt, Layout *out) {
    if (!mt || mt->majortype != MEDIATYPE_Video) return false;
    const BITMAPINFOHEADER *bih;
    REFERENCE_TIME interval;
    const RECT *target;
    if (mt->formattype == FORMAT_VideoInfo && mt->cbFormat >= sizeof(VIDEOINFOHEADER) && mt->pbFormat) {
        auto *vih = (const VIDEOINFOHEADER *)mt->pbFormat;
        bih = &vih->bmiHeader;
        interval = vih->AvgTimePerFrame;
        target = &vih->rcTarget;
    } else if (mt->formattype == FORMAT_VideoInfo2 && mt->cbFormat >= sizeof(VIDEOINFOHEADER2) && mt->pbFormat) {
        auto *vih = (const VIDEOINFOHEADER2 *)mt->pbFormat;
        bih = &vih->bmiHeader;
        interval = vih->AvgTimePerFrame;
        target = &vih->rcTarget;
    } else {
        return false;
    }
    Layout l;
    if (mt->subtype == MEDIASUBTYPE_YUY2 && bih->biCompression == MAKEFOURCC('Y', 'U', 'Y', '2')) l.nv12 = false;
    else if (mt->subtype == MEDIASUBTYPE_NV12 && bih->biCompression == MAKEFOURCC('N', 'V', '1', '2')) l.nv12 = true;
    else return false;
    int bufw = bih->biWidth, h = bih->biHeight < 0 ? -bih->biHeight : bih->biHeight;
    /* A renderer can ask for a wider buffer (stride) than the picture via rcTarget. */
    int w = (target->right > target->left) ? target->right - target->left : bufw;
    if (target->bottom > target->top) h = target->bottom - target->top;
    if (w < 16 || h < 16 || w > 4096 || h > 4096 || (w & 1) || (h & 1) || bufw < w) return false;
    l.width = w;
    l.height = h;
    l.stride = l.nv12 ? bufw : bufw * 2;
    l.size = l.nv12 ? (DWORD)(bufw * h * 3 / 2) : (DWORD)(bufw * 2 * h);
    l.interval = interval > 0 ? interval : kDefaultInterval;
    if (l.interval < kSecond / 60) l.interval = kSecond / 60;
    *out = l;
    return true;
}

/* Does mt (possibly with GUID_NULL wildcards, as in IPin::Connect) match the candidate? */
bool PartialMatch(const AM_MEDIA_TYPE *mt, const AM_MEDIA_TYPE *candidate) {
    if (!mt) return true;
    if (mt->majortype != GUID_NULL && mt->majortype != candidate->majortype) return false;
    if (mt->subtype != GUID_NULL && mt->subtype != candidate->subtype) return false;
    if (mt->formattype != GUID_NULL && mt->formattype != candidate->formattype) return false;
    return true;
}

bool FullySpecified(const AM_MEDIA_TYPE *mt) {
    return mt && mt->majortype != GUID_NULL && mt->subtype != GUID_NULL && mt->formattype != GUID_NULL &&
           mt->pbFormat;
}

/* ---------- enumerators ---------- */

class EnumMediaTypes : public IEnumMediaTypes, ModuleObject {
public:
    explicit EnumMediaTypes(REFERENCE_TIME interval, int pos = 0) : interval_(interval), pos_(pos) {}

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumMediaTypes) {
            *ppv = static_cast<IEnumMediaTypes *>(this);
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

    STDMETHODIMP Next(ULONG n, AM_MEDIA_TYPE **out, ULONG *fetched) override {
        if (!out) return E_POINTER;
        if (n > 1 && !fetched) return E_INVALIDARG;
        ULONG got = 0;
        while (got < n && pos_ < kFormatCount) {
            AM_MEDIA_TYPE mt;
            if (FAILED(BuildMediaType(&mt, kFormats[pos_], interval_))) break;
            out[got] = CreateMediaType(&mt);
            FreeMediaType(mt);
            if (!out[got]) break;
            got++;
            pos_++;
        }
        if (fetched) *fetched = got;
        return got == n ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG n) override {
        pos_ += (int)n;
        if (pos_ > kFormatCount) {
            pos_ = kFormatCount;
            return S_FALSE;
        }
        return S_OK;
    }
    STDMETHODIMP Reset() override {
        pos_ = 0;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumMediaTypes **out) override {
        if (!out) return E_POINTER;
        *out = new (std::nothrow) EnumMediaTypes(interval_, pos_);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

private:
    LONG ref_ = 1;
    REFERENCE_TIME interval_;
    int pos_;
};

class EnumPins : public IEnumPins, ModuleObject {
public:
    explicit EnumPins(IPin *pin, bool done = false) : pin_(pin), done_(done) { pin_->AddRef(); }
    ~EnumPins() { pin_->Release(); }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumPins) {
            *ppv = static_cast<IEnumPins *>(this);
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

    STDMETHODIMP Next(ULONG n, IPin **out, ULONG *fetched) override {
        if (!out) return E_POINTER;
        if (n > 1 && !fetched) return E_INVALIDARG;
        ULONG got = 0;
        if (n && !done_) {
            out[0] = pin_;
            pin_->AddRef();
            done_ = true;
            got = 1;
        }
        if (fetched) *fetched = got;
        return got == n ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG n) override {
        if (!n) return S_OK;
        bool was = done_;
        done_ = true;
        return (!was && n == 1) ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        done_ = false;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumPins **out) override {
        if (!out) return E_POINTER;
        *out = new (std::nothrow) EnumPins(pin_, done_);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

private:
    LONG ref_ = 1;
    IPin *pin_;
    bool done_;
};

/* ---------- filter and pin ---------- */

class CaptureFilter;

class OutputPin : public IPin, public IAMStreamConfig, public IKsPropertySet, public IQualityControl {
public:
    explicit OutputPin(CaptureFilter *filter) : filter_(filter) {}
    ~OutputPin();

    // IUnknown: the pin lives and dies with its filter.
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IPin
    STDMETHODIMP Connect(IPin *receive, const AM_MEDIA_TYPE *mt) override;
    STDMETHODIMP ReceiveConnection(IPin *, const AM_MEDIA_TYPE *) override { return E_UNEXPECTED; }
    STDMETHODIMP Disconnect() override;
    STDMETHODIMP ConnectedTo(IPin **pin) override;
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE *mt) override;
    STDMETHODIMP QueryPinInfo(PIN_INFO *info) override;
    STDMETHODIMP QueryDirection(PIN_DIRECTION *dir) override {
        if (!dir) return E_POINTER;
        *dir = PINDIR_OUTPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR *id) override {
        if (!id) return E_POINTER;
        *id = (LPWSTR)CoTaskMemAlloc(sizeof kPinName);
        if (!*id) return E_OUTOFMEMORY;
        memcpy(*id, kPinName, sizeof kPinName);
        return S_OK;
    }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE *mt) override {
        Layout l;
        return ParseMediaType(mt, &l) ? S_OK : S_FALSE;
    }
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes **e) override;
    STDMETHODIMP QueryInternalConnections(IPin **, ULONG *) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return E_UNEXPECTED; }
    STDMETHODIMP BeginFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP EndFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return S_OK; }

    // IAMStreamConfig
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE *mt) override;
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE **mt) override;
    STDMETHODIMP GetNumberOfCapabilities(int *count, int *size) override {
        if (!count || !size) return E_POINTER;
        *count = kFormatCount;
        *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
        return S_OK;
    }
    STDMETHODIMP GetStreamCaps(int index, AM_MEDIA_TYPE **mt, BYTE *caps) override;

    // IKsPropertySet: tells apps this is a capture pin.
    STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Get(REFGUID set, DWORD id, LPVOID, DWORD, LPVOID data, DWORD size, DWORD *returned) override {
        if (set != AMPROPSETID_Pin) return E_PROP_SET_UNSUPPORTED;
        if (id != AMPROPERTY_PIN_CATEGORY) return E_PROP_ID_UNSUPPORTED;
        if (returned) *returned = sizeof(GUID);
        if (!data) return returned ? S_OK : E_POINTER;
        if (size < sizeof(GUID)) return E_UNEXPECTED;
        *(GUID *)data = PIN_CATEGORY_CAPTURE;
        return S_OK;
    }
    STDMETHODIMP QuerySupported(REFGUID set, DWORD id, DWORD *support) override {
        if (set != AMPROPSETID_Pin) return E_PROP_SET_UNSUPPORTED;
        if (id != AMPROPERTY_PIN_CATEGORY) return E_PROP_ID_UNSUPPORTED;
        if (support) *support = KSPROPERTY_SUPPORT_GET;
        return S_OK;
    }

    // IQualityControl: a live source can't slow down usefully; ignore.
    STDMETHODIMP Notify(IBaseFilter *, Quality) override { return S_OK; }
    STDMETHODIMP SetSink(IQualityControl *) override { return S_OK; }

    /* Called by the filter on state changes, under the filter lock. */
    HRESULT Activate();
    void Deactivate();

private:
    HRESULT TryConnect(IPin *receive, const AM_MEDIA_TYPE *mt);
    HRESULT DecideAllocator(IMemInputPin *input, const Layout &l);
    void ReleaseConnection();
    static DWORD WINAPI ThreadProc(void *self) { return ((OutputPin *)self)->Stream(); }
    DWORD Stream();

    CaptureFilter *filter_;
    IPin *connected_ = nullptr;
    IMemInputPin *input_ = nullptr;
    IMemAllocator *alloc_ = nullptr;
    AM_MEDIA_TYPE mt_ = {};
    bool has_mt_ = false;
    AM_MEDIA_TYPE preferred_ = {};   /* from IAMStreamConfig::SetFormat */
    bool has_preferred_ = false;
    HANDLE thread_ = nullptr, stop_ = nullptr;
};

class CaptureFilter : public IBaseFilter, public IAMFilterMiscFlags, ModuleObject {
public:
    CaptureFilter() : pin_(this) { InitializeCriticalSection(&lock_); }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IPersist || riid == IID_IMediaFilter || riid == IID_IBaseFilter)
            *ppv = static_cast<IBaseFilter *>(this);
        else if (riid == IID_IAMFilterMiscFlags)
            *ppv = static_cast<IAMFilterMiscFlags *>(this);
        else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }

    // IPersist
    STDMETHODIMP GetClassID(CLSID *clsid) override {
        if (!clsid) return E_POINTER;
        *clsid = CLSID_WcdFilter;
        return S_OK;
    }

    // IMediaFilter
    STDMETHODIMP Stop() override {
        Lock l(this);
        if (state_ != State_Stopped) pin_.Deactivate();
        state_ = State_Stopped;
        return S_OK;
    }
    STDMETHODIMP Pause() override {
        Lock l(this);
        if (state_ == State_Stopped) {
            HRESULT hr = pin_.Activate();
            if (FAILED(hr)) return hr;
        }
        state_ = State_Paused;
        return S_OK;
    }
    STDMETHODIMP Run(REFERENCE_TIME start) override {
        Lock l(this);
        if (state_ == State_Stopped) {
            HRESULT hr = pin_.Activate();
            if (FAILED(hr)) return hr;
        }
        start_ = start;
        state_ = State_Running;
        return S_OK;
    }
    STDMETHODIMP GetState(DWORD, FILTER_STATE *state) override {
        if (!state) return E_POINTER;
        Lock l(this);
        *state = state_;
        return state_ == State_Paused ? VFW_S_CANT_CUE : S_OK;   /* live source: no data while paused */
    }
    STDMETHODIMP SetSyncSource(IReferenceClock *clock) override {
        Lock l(this);
        if (clock) clock->AddRef();
        if (clock_) clock_->Release();
        clock_ = clock;
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock **clock) override {
        if (!clock) return E_POINTER;
        Lock l(this);
        *clock = clock_;
        if (clock_) clock_->AddRef();
        return S_OK;
    }

    // IBaseFilter
    STDMETHODIMP EnumPins(IEnumPins **e) override {
        if (!e) return E_POINTER;
        *e = new (std::nothrow) ::EnumPins(&pin_);
        return *e ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP FindPin(LPCWSTR id, IPin **pin) override {
        if (!id || !pin) return E_POINTER;
        if (wcscmp(id, kPinName)) {
            *pin = nullptr;
            return VFW_E_NOT_FOUND;
        }
        *pin = &pin_;
        pin_.AddRef();
        return S_OK;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO *info) override {
        if (!info) return E_POINTER;
        Lock l(this);
        wcscpy_s(info->achName, name_);
        info->pGraph = graph_;
        if (graph_) graph_->AddRef();
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph *graph, LPCWSTR name) override {
        Lock l(this);
        graph_ = graph;   /* not AddRef'd: the graph owns us */
        wcscpy_s(name_, name ? name : L"");
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR *) override { return E_NOTIMPL; }

    // IAMFilterMiscFlags
    STDMETHODIMP_(ULONG) GetMiscFlags() override { return AM_FILTER_MISC_FLAGS_IS_SOURCE; }

    struct Lock {
        explicit Lock(CaptureFilter *f) : f_(f) { EnterCriticalSection(&f_->lock_); }
        ~Lock() { LeaveCriticalSection(&f_->lock_); }
        CaptureFilter *f_;
    };

    FILTER_STATE State() {
        Lock l(this);
        return state_;
    }
    /* Stream time now, or -1 without a clock. */
    REFERENCE_TIME StreamTime() {
        Lock l(this);
        REFERENCE_TIME now;
        if (!clock_ || FAILED(clock_->GetTime(&now))) return -1;
        return now - start_;
    }
    IFilterGraph *Graph() { return graph_; }

    CRITICAL_SECTION lock_;

private:
    ~CaptureFilter() {
        Stop();
        if (clock_) clock_->Release();
        DeleteCriticalSection(&lock_);
    }

    LONG ref_ = 1;
    OutputPin pin_;
    FILTER_STATE state_ = State_Stopped;
    IReferenceClock *clock_ = nullptr;
    REFERENCE_TIME start_ = 0;
    IFilterGraph *graph_ = nullptr;
    WCHAR name_[MAX_FILTER_NAME] = {};
};

OutputPin::~OutputPin() {
    ReleaseConnection();
    if (has_preferred_) FreeMediaType(preferred_);
}

STDMETHODIMP OutputPin::QueryInterface(REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IPin) *ppv = static_cast<IPin *>(this);
    else if (riid == IID_IAMStreamConfig) *ppv = static_cast<IAMStreamConfig *>(this);
    else if (riid == IID_IKsPropertySet) *ppv = static_cast<IKsPropertySet *>(this);
    else if (riid == IID_IQualityControl) *ppv = static_cast<IQualityControl *>(this);
    else {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) OutputPin::AddRef() { return filter_->AddRef(); }
STDMETHODIMP_(ULONG) OutputPin::Release() { return filter_->Release(); }

STDMETHODIMP OutputPin::Connect(IPin *receive, const AM_MEDIA_TYPE *mt) {
    if (!receive) return E_POINTER;
    CaptureFilter::Lock l(filter_);
    if (connected_) return VFW_E_ALREADY_CONNECTED;
    if (filter_->State() != State_Stopped) return VFW_E_NOT_STOPPED;

    if (FullySpecified(mt)) return TryConnect(receive, mt);
    if (has_preferred_ && PartialMatch(mt, &preferred_) && SUCCEEDED(TryConnect(receive, &preferred_))) return S_OK;
    REFERENCE_TIME interval = kDefaultInterval;
    Layout pl;
    if (has_preferred_ && ParseMediaType(&preferred_, &pl)) interval = pl.interval;
    for (int i = 0; i < kFormatCount; i++) {
        AM_MEDIA_TYPE candidate;
        if (FAILED(BuildMediaType(&candidate, kFormats[i], interval))) return E_OUTOFMEMORY;
        HRESULT hr = PartialMatch(mt, &candidate) ? TryConnect(receive, &candidate) : E_FAIL;
        FreeMediaType(candidate);
        if (SUCCEEDED(hr)) return S_OK;
    }
    return VFW_E_NO_ACCEPTABLE_TYPES;
}

HRESULT OutputPin::TryConnect(IPin *receive, const AM_MEDIA_TYPE *mt) {
    Layout l;
    if (!ParseMediaType(mt, &l)) return VFW_E_TYPE_NOT_ACCEPTED;
    HRESULT hr = receive->ReceiveConnection(this, mt);
    if (FAILED(hr)) return hr;
    IMemInputPin *input = nullptr;
    hr = receive->QueryInterface(IID_IMemInputPin, (void **)&input);
    if (SUCCEEDED(hr)) {
        connected_ = receive;
        connected_->AddRef();
        input_ = input;
        hr = CopyMediaType(&mt_, mt);
        has_mt_ = SUCCEEDED(hr);
        if (SUCCEEDED(hr)) hr = DecideAllocator(input_, l);
    }
    if (FAILED(hr)) {
        receive->Disconnect();
        ReleaseConnection();
    }
    return hr;
}

HRESULT OutputPin::DecideAllocator(IMemInputPin *input, const Layout &l) {
    ALLOCATOR_PROPERTIES req = {};
    input->GetAllocatorRequirements(&req);
    auto tryAlloc = [&](IMemAllocator *a) -> HRESULT {
        ALLOCATOR_PROPERTIES want = req, got = {};
        if (want.cBuffers < 3) want.cBuffers = 3;
        if (want.cbBuffer < (long)l.size) want.cbBuffer = (long)l.size;
        if (want.cbAlign < 1) want.cbAlign = 1;
        HRESULT hr = a->SetProperties(&want, &got);
        if (FAILED(hr)) return hr;
        if (got.cbBuffer < (long)l.size) return E_FAIL;
        return input->NotifyAllocator(a, FALSE);
    };
    IMemAllocator *a = nullptr;
    if (SUCCEEDED(input->GetAllocator(&a))) {
        if (SUCCEEDED(tryAlloc(a))) {
            alloc_ = a;
            return S_OK;
        }
        a->Release();
        a = nullptr;
    }
    HRESULT hr = CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, (void **)&a);
    if (FAILED(hr)) return hr;
    hr = tryAlloc(a);
    if (FAILED(hr)) {
        a->Release();
        return hr;
    }
    alloc_ = a;
    return S_OK;
}

void OutputPin::ReleaseConnection() {
    if (alloc_) alloc_->Release();
    if (input_) input_->Release();
    if (connected_) connected_->Release();
    alloc_ = nullptr;
    input_ = nullptr;
    connected_ = nullptr;
    if (has_mt_) FreeMediaType(mt_);
    has_mt_ = false;
}

STDMETHODIMP OutputPin::Disconnect() {
    CaptureFilter::Lock l(filter_);
    if (filter_->State() != State_Stopped) return VFW_E_NOT_STOPPED;
    if (!connected_) return S_FALSE;
    ReleaseConnection();
    return S_OK;
}

STDMETHODIMP OutputPin::ConnectedTo(IPin **pin) {
    if (!pin) return E_POINTER;
    CaptureFilter::Lock l(filter_);
    *pin = connected_;
    if (!connected_) return VFW_E_NOT_CONNECTED;
    connected_->AddRef();
    return S_OK;
}

STDMETHODIMP OutputPin::ConnectionMediaType(AM_MEDIA_TYPE *mt) {
    if (!mt) return E_POINTER;
    CaptureFilter::Lock l(filter_);
    if (!connected_ || !has_mt_) {
        ZeroMemory(mt, sizeof *mt);
        return VFW_E_NOT_CONNECTED;
    }
    return CopyMediaType(mt, &mt_);
}

STDMETHODIMP OutputPin::QueryPinInfo(PIN_INFO *info) {
    if (!info) return E_POINTER;
    info->pFilter = filter_;
    filter_->AddRef();
    info->dir = PINDIR_OUTPUT;
    wcscpy_s(info->achName, kPinName);
    return S_OK;
}

STDMETHODIMP OutputPin::EnumMediaTypes(IEnumMediaTypes **e) {
    if (!e) return E_POINTER;
    CaptureFilter::Lock l(filter_);
    REFERENCE_TIME interval = kDefaultInterval;
    Layout pl;
    if (has_preferred_ && ParseMediaType(&preferred_, &pl)) interval = pl.interval;
    *e = new (std::nothrow) ::EnumMediaTypes(interval);
    return *e ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP OutputPin::SetFormat(AM_MEDIA_TYPE *mt) {
    CaptureFilter::Lock l(filter_);
    if (filter_->State() != State_Stopped) return VFW_E_NOT_STOPPED;
    if (!mt) {   /* reset to the default */
        if (has_preferred_) FreeMediaType(preferred_);
        has_preferred_ = false;
        return S_OK;
    }
    Layout layout;
    if (!ParseMediaType(mt, &layout)) return VFW_E_INVALIDMEDIATYPE;
    if (connected_ && connected_->QueryAccept(mt) != S_OK) return VFW_E_INVALIDMEDIATYPE;
    if (has_preferred_) FreeMediaType(preferred_);
    has_preferred_ = SUCCEEDED(CopyMediaType(&preferred_, mt));
    if (connected_ && filter_->Graph()) filter_->Graph()->Reconnect(this);
    return S_OK;
}

STDMETHODIMP OutputPin::GetFormat(AM_MEDIA_TYPE **mt) {
    if (!mt) return E_POINTER;
    CaptureFilter::Lock l(filter_);
    if (has_mt_) *mt = CreateMediaType(&mt_);
    else if (has_preferred_) *mt = CreateMediaType(&preferred_);
    else {
        AM_MEDIA_TYPE d;
        if (FAILED(BuildMediaType(&d, kFormats[0], kDefaultInterval))) return E_OUTOFMEMORY;
        *mt = CreateMediaType(&d);
        FreeMediaType(d);
    }
    return *mt ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP OutputPin::GetStreamCaps(int index, AM_MEDIA_TYPE **mt, BYTE *capsOut) {
    if (!mt || !capsOut) return E_POINTER;
    if (index < 0 || index >= kFormatCount) return S_FALSE;
    const Format &f = kFormats[index];
    AM_MEDIA_TYPE d;
    if (FAILED(BuildMediaType(&d, f, kDefaultInterval))) return E_OUTOFMEMORY;
    *mt = CreateMediaType(&d);
    FreeMediaType(d);
    if (!*mt) return E_OUTOFMEMORY;
    auto *caps = (VIDEO_STREAM_CONFIG_CAPS *)capsOut;
    ZeroMemory(caps, sizeof *caps);
    SIZE size = { f.width, f.height };
    LONG bits = f.width * f.height * f.bits;
    caps->guid = FORMAT_VideoInfo;
    caps->InputSize = size;
    caps->MinCroppingSize = size;
    caps->MaxCroppingSize = size;
    caps->CropGranularityX = caps->CropGranularityY = 1;
    caps->CropAlignX = caps->CropAlignY = 1;
    caps->MinOutputSize = size;
    caps->MaxOutputSize = size;
    caps->OutputGranularityX = caps->OutputGranularityY = 1;
    caps->MinFrameInterval = kSecond / 30;
    caps->MaxFrameInterval = kSecond / 15;
    caps->MinBitsPerSecond = bits * 15;
    caps->MaxBitsPerSecond = bits * 30;
    return S_OK;
}

HRESULT OutputPin::Activate() {
    if (!connected_ || !alloc_) return S_OK;   /* unconnected pins just sit there */
    HRESULT hr = alloc_->Commit();
    if (FAILED(hr)) return hr;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = stop_ ? CreateThread(nullptr, 0, ThreadProc, this, 0, nullptr) : nullptr;
    if (!thread_) {
        if (stop_) CloseHandle(stop_);
        stop_ = nullptr;
        alloc_->Decommit();
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

void OutputPin::Deactivate() {
    if (!thread_) return;
    SetEvent(stop_);
    alloc_->Decommit();   /* wakes a thread blocked in GetBuffer */
    /* The thread takes the filter lock briefly; let it finish without holding ours. */
    LeaveCriticalSection(&filter_->lock_);
    WaitForSingleObject(thread_, INFINITE);
    EnterCriticalSection(&filter_->lock_);
    CloseHandle(thread_);
    CloseHandle(stop_);
    thread_ = stop_ = nullptr;
}

DWORD OutputPin::Stream() {
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    FrameReader reader(false);
    Layout l;
    IMemInputPin *input;
    {
        CaptureFilter::Lock lock(filter_);
        if (!has_mt_ || !ParseMediaType(&mt_, &l)) l = { false, 1280, 720, 2560, 1280 * 720 * 2, kDefaultInterval };
        input = input_;
        input->AddRef();
    }
    double interval = (double)l.interval / kSecond, next = wcd_now_s();
    REFERENCE_TIME frames = 0;
    bool first = true;

    for (;;) {
        double wait = next - wcd_now_s();
        if (WaitForSingleObject(stop_, wait > 0 ? (DWORD)(wait * 1000) : 0) != WAIT_TIMEOUT) break;
        double now = wcd_now_s();
        next = (now - next > interval) ? now + interval : next + interval;   /* no bursts after a stall */
        if (filter_->State() != State_Running) continue;

        IMediaSample *sample = nullptr;
        if (FAILED(alloc_->GetBuffer(&sample, nullptr, nullptr, 0))) break;   /* decommitted: stopping */

        /* A renderer may switch us to another stride by attaching a new type to a sample. */
        AM_MEDIA_TYPE *changed = nullptr;
        if (sample->GetMediaType(&changed) == S_OK && changed) {
            Layout nl;
            if (ParseMediaType(changed, &nl)) {
                CaptureFilter::Lock lock(filter_);
                if (has_mt_) FreeMediaType(mt_);
                has_mt_ = SUCCEEDED(CopyMediaType(&mt_, changed));
                l = nl;
            }
            DeleteMediaType(changed);
        }

        BYTE *p = nullptr;
        if (SUCCEEDED(sample->GetPointer(&p)) && sample->GetSize() >= (long)l.size) {
            if (l.nv12) reader.RenderNV12(p, l.stride, p + (size_t)l.stride * l.height, l.stride, l.width, l.height);
            else reader.RenderYUY2(p, l.stride, l.width, l.height);
            sample->SetActualDataLength((long)l.size);
            REFERENCE_TIME t0 = filter_->StreamTime();
            if (t0 < 0) t0 = frames * l.interval;
            REFERENCE_TIME t1 = t0 + l.interval;
            sample->SetTime(&t0, &t1);
            sample->SetSyncPoint(TRUE);
            sample->SetDiscontinuity(first ? TRUE : FALSE);
            first = false;
            frames++;
            HRESULT hr = input->Receive(sample);
            if (hr != S_OK) {   /* S_FALSE or an error: downstream wants no more until restarted */
                sample->Release();
                WaitForSingleObject(stop_, INFINITE);
                break;
            }
        }
        sample->Release();
    }
    input->Release();
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

} // namespace

HRESULT CreateCaptureFilter(REFIID riid, void **ppv) {
    auto *f = new (std::nothrow) CaptureFilter();
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

HRESULT RegisterCaptureFilter(bool enable) {
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFilterMapper2 *mapper = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2,
                                  (void **)&mapper);
    if (SUCCEEDED(hr)) {
        /* Remove any earlier registration first, so re-registering is clean. */
        mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory, WCD_CLSID_FILTER_STR, CLSID_WcdFilter);
        if (enable) {
            REGPINTYPES type = { &MEDIATYPE_Video, &MEDIASUBTYPE_NULL };
            REGFILTERPINS pin = { const_cast<LPWSTR>(kPinName), FALSE, TRUE, FALSE, FALSE, &CLSID_NULL, nullptr, 1, &type };
            REGFILTER2 rf = {};
            rf.dwVersion = 1;
            rf.dwMerit = MERIT_DO_NOT_USE;
            rf.cPins = 1;
            rf.rgPins = &pin;
            hr = mapper->RegisterFilter(CLSID_WcdFilter, WCD_CAMERA_NAME, nullptr, &CLSID_VideoInputDeviceCategory,
                                        WCD_CLSID_FILTER_STR, &rf);
        } else {
            hr = S_OK;
        }
        mapper->Release();
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return hr;
}
