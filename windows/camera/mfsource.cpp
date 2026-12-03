/*
 * Media Foundation virtual camera source (Windows 11).
 *
 * The app registers the camera with MFCreateVirtualCamera(CLSID_WcdMediaSource).
 * When a video app opens it, Windows' Frame Server service creates our
 * IMFActivate, which creates the media source: one NV12 video stream that
 * hands out the app's newest frame (or "no signal") on each RequestSample.
 *
 * Frame Server pulls samples; we pace them to the selected frame rate so a
 * fast consumer can't spin, using MF work items rather than blocking its thread.
 */
#include <windows.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>   // IKsControl (ks.h declares it only for kernel mode)
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <wrl/client.h>

#include <deque>
#include <mutex>
#include <new>
#include <vector>

#include "module.h"
#include "reader.h"

using Microsoft::WRL::ComPtr;

namespace {

#define RETURN_IF_FAILED(expr) do { HRESULT hr_ = (expr); if (FAILED(hr_)) return hr_; } while (0)

struct VideoMode { UINT32 width, height; };
/* Same choices as the desktop app. The first one is the default; the app scales or crops
   whatever the phone sends to the mode the video app picks. */
const VideoMode kModes[] = { { 1280, 720 }, { 1920, 1080 }, { 640, 480 } };
const UINT32 kRates[] = { 30, 24, 15 };

HRESULT CreateVideoType(UINT32 w, UINT32 h, UINT32 fps, IMFMediaType **out) {
    ComPtr<IMFMediaType> t;
    RETURN_IF_FAILED(MFCreateMediaType(&t));
    RETURN_IF_FAILED(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    RETURN_IF_FAILED(t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    RETURN_IF_FAILED(MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, w, h));
    RETURN_IF_FAILED(MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, fps, 1));
    RETURN_IF_FAILED(MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_DEFAULT_STRIDE, w));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_SAMPLE_SIZE, w * h * 3 / 2));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_AVG_BITRATE, w * h * 12 * fps));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709));
    *out = t.Detach();
    return S_OK;
}

/* Frame Server talks to sources as if they were KS drivers; we have no controls. ERROR_SET_NOT_FOUND
   is what a driver without a handler returns. */
#define KS_NO_CONTROLS                                                                               \
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG *) override {                 \
        return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);                                              \
    }                                                                                                \
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *) override {                     \
        return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);                                              \
    }                                                                                                \
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG *) override {                       \
        return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);                                              \
    }

/* ---------------------------------------------------------------- stream */

class MediaStream : public IMFMediaStream2, public IKsControl, public IMFAsyncCallback, ModuleObject {
public:
    HRESULT Initialize(IMFMediaSource *source) {
        source_ = source;
        RETURN_IF_FAILED(MFCreateEventQueue(&queue_));

        std::vector<ComPtr<IMFMediaType>> types;
        for (const auto &m : kModes)
            for (UINT32 fps : kRates) {
                ComPtr<IMFMediaType> t;
                RETURN_IF_FAILED(CreateVideoType(m.width, m.height, fps, &t));
                types.push_back(t);
            }
        std::vector<IMFMediaType *> raw;
        for (auto &t : types) raw.push_back(t.Get());
        RETURN_IF_FAILED(MFCreateStreamDescriptor(0, (DWORD)raw.size(), raw.data(), &desc_));
        ComPtr<IMFMediaTypeHandler> handler;
        RETURN_IF_FAILED(desc_->GetMediaTypeHandler(&handler));
        RETURN_IF_FAILED(handler->SetCurrentMediaType(raw[0]));

        RETURN_IF_FAILED(MFCreateAttributes(&attrs_, 4));
        IMFAttributes *sets[] = { attrs_.Get(), desc_.Get() };
        for (IMFAttributes *a : sets) {
            RETURN_IF_FAILED(a->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE));
            RETURN_IF_FAILED(a->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0));
            RETURN_IF_FAILED(a->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1));
            RETURN_IF_FAILED(a->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color));
        }
        RETURN_IF_FAILED(MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&alloc_)));
        return S_OK;
    }

    IMFStreamDescriptor *Descriptor() { return desc_.Get(); }
    IMFAttributes *Attributes() { return attrs_.Get(); }

    HRESULT Start(const PROPVARIANT *startTime) {
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        ComPtr<IMFMediaTypeHandler> handler;
        ComPtr<IMFMediaType> type;
        RETURN_IF_FAILED(desc_->GetMediaTypeHandler(&handler));
        RETURN_IF_FAILED(handler->GetCurrentMediaType(&type));
        UINT32 num = 30, den = 1;
        RETURN_IF_FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width_, &height_));
        MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
        if (!num || !den) { num = 30; den = 1; }
        interval_ = 10000000LL * den / num;
        alloc_->UninitializeSampleAllocator();
        RETURN_IF_FAILED(alloc_->InitializeSampleAllocator(4, type.Get()));
        CancelWorkLocked();
        pending_.clear();
        next_due_ = 0;
        state_ = MF_STREAM_STATE_RUNNING;
        return queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, startTime);
    }

    HRESULT Stop() {
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        StopLocked();
        return queue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
    }

    void Shutdown() {
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return;
        StopLocked();
        shutdown_ = true;
        if (queue_) queue_->Shutdown();
        source_.Reset();
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaStream) ||
            riid == __uuidof(IMFMediaStream2))
            *ppv = static_cast<IMFMediaStream2 *>(this);
        else if (riid == __uuidof(IKsControl))
            *ppv = static_cast<IKsControl *>(this);
        else if (riid == __uuidof(IMFAsyncCallback))
            *ppv = static_cast<IMFAsyncCallback *>(this);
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

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **ev) override {
        ComPtr<IMFMediaEventQueue> q;
        {
            std::lock_guard<std::recursive_mutex> lock(m_);
            if (shutdown_) return MF_E_SHUTDOWN;
            q = queue_;
        }
        return q->GetEvent(flags, ev);   /* may block: not under our lock */
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *state) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        return shutdown_ ? MF_E_SHUTDOWN : queue_->BeginGetEvent(cb, state);
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *result, IMFMediaEvent **ev) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        return shutdown_ ? MF_E_SHUTDOWN : queue_->EndGetEvent(result, ev);
    }
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID ext, HRESULT status, const PROPVARIANT *value) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        return shutdown_ ? MF_E_SHUTDOWN : queue_->QueueEventParamVar(type, ext, status, value);
    }

    // IMFMediaStream
    STDMETHODIMP GetMediaSource(IMFMediaSource **source) override {
        if (!source) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        return source_.CopyTo(source);
    }
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor **desc) override {
        if (!desc) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        return desc_.CopyTo(desc);
    }
    STDMETHODIMP RequestSample(IUnknown *token) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
        pending_.emplace_back(token);
        ScheduleLocked();
        return S_OK;
    }

    // IMFMediaStream2
    STDMETHODIMP SetStreamState(MF_STREAM_STATE value) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        if (value == state_) return S_OK;
        switch (value) {
        case MF_STREAM_STATE_STOPPED: StopLocked(); return S_OK;
        case MF_STREAM_STATE_PAUSED:
            if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALID_STATE_TRANSITION;
            state_ = value;
            CancelWorkLocked();
            return S_OK;
        case MF_STREAM_STATE_RUNNING:
            if (state_ != MF_STREAM_STATE_PAUSED) return MF_E_INVALID_STATE_TRANSITION;
            state_ = value;
            ScheduleLocked();
            return S_OK;
        default: return MF_E_INVALID_STATE_TRANSITION;
        }
    }
    STDMETHODIMP GetStreamState(MF_STREAM_STATE *value) override {
        if (!value) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        *value = state_;
        return S_OK;
    }

    KS_NO_CONTROLS

    // IMFAsyncCallback: a scheduled delivery is due.
    STDMETHODIMP GetParameters(DWORD *, DWORD *) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult *) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        scheduled_ = false;
        work_key_ = 0;
        if (!shutdown_ && state_ == MF_STREAM_STATE_RUNNING) ScheduleLocked();
        return S_OK;
    }

private:
    ~MediaStream() = default;

    void StopLocked() {
        state_ = MF_STREAM_STATE_STOPPED;
        CancelWorkLocked();
        pending_.clear();
        if (alloc_) alloc_->UninitializeSampleAllocator();
    }

    void CancelWorkLocked() {
        if (scheduled_) MFCancelWorkItem(work_key_);
        scheduled_ = false;
        work_key_ = 0;
    }

    /* Delivers every request that is due, then schedules a wake-up for the next one. */
    void ScheduleLocked() {
        while (!pending_.empty() && !scheduled_) {
            LONGLONG now = MFGetSystemTime();
            if (next_due_ && now < next_due_) {
                LONGLONG ms = (next_due_ - now + 9999) / 10000;
                if (SUCCEEDED(MFScheduleWorkItem(this, nullptr, -ms, &work_key_))) {
                    scheduled_ = true;
                    return;
                }
            }
            /* After a gap (or on the first frame) restart the clock instead of bursting to catch up. */
            next_due_ = (next_due_ && now - next_due_ < interval_) ? next_due_ + interval_ : now + interval_;
            if (FAILED(DeliverLocked(now))) {
                /* All samples are in use downstream: try again a little later. */
                if (SUCCEEDED(MFScheduleWorkItem(this, nullptr, -5, &work_key_))) scheduled_ = true;
                return;
            }
        }
    }

    HRESULT DeliverLocked(LONGLONG now) {
        ComPtr<IMFSample> sample;
        RETURN_IF_FAILED(alloc_->AllocateSample(&sample));
        ComPtr<IMFMediaBuffer> buffer;
        RETURN_IF_FAILED(sample->GetBufferByIndex(0, &buffer));
        ComPtr<IMF2DBuffer2> buffer2d;
        int w = (int)width_, h = (int)height_;
        if (SUCCEEDED(buffer.As(&buffer2d))) {
            BYTE *scan0, *start;
            LONG pitch;
            DWORD len;
            RETURN_IF_FAILED(buffer2d->Lock2DSize(MF2DBuffer_LockFlags_Write, &scan0, &pitch, &start, &len));
            reader_.RenderNV12(scan0, pitch, scan0 + (size_t)pitch * h, pitch, w, h);
            buffer2d->Unlock2D();
            DWORD contiguous = 0;
            if (SUCCEEDED(buffer2d->GetContiguousLength(&contiguous))) buffer->SetCurrentLength(contiguous);
        } else {
            BYTE *p;
            DWORD max;
            RETURN_IF_FAILED(buffer->Lock(&p, &max, nullptr));
            if (max < (DWORD)(w * h * 3 / 2)) {
                buffer->Unlock();
                return E_UNEXPECTED;
            }
            reader_.RenderNV12(p, w, p + (size_t)w * h, w, w, h);
            buffer->Unlock();
            buffer->SetCurrentLength((DWORD)(w * h * 3 / 2));
        }
        RETURN_IF_FAILED(sample->SetSampleTime(now));
        RETURN_IF_FAILED(sample->SetSampleDuration(interval_));
        ComPtr<IUnknown> token = pending_.front();
        pending_.pop_front();
        if (token) sample->SetUnknown(MFSampleExtension_Token, token.Get());
        return queue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
    }

    LONG ref_ = 1;
    std::recursive_mutex m_;
    bool shutdown_ = false;
    MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
    ComPtr<IMFMediaSource> source_;   /* released at Shutdown, which breaks the cycle */
    ComPtr<IMFMediaEventQueue> queue_;
    ComPtr<IMFStreamDescriptor> desc_;
    ComPtr<IMFAttributes> attrs_;
    ComPtr<IMFVideoSampleAllocatorEx> alloc_;
    std::deque<ComPtr<IUnknown>> pending_;
    MFWORKITEM_KEY work_key_ = 0;
    bool scheduled_ = false;
    UINT32 width_ = 1280, height_ = 720;
    LONGLONG interval_ = 333333, next_due_ = 0;
    FrameReader reader_{ true };
};

/* ---------------------------------------------------------------- source */

class MediaSource : public IMFMediaSourceEx, public IMFGetService, public IKsControl, ModuleObject {
public:
    HRESULT Initialize() {
        RETURN_IF_FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
        started_mf_ = true;
        RETURN_IF_FAILED(MFCreateAttributes(&attrs_, 4));
        RETURN_IF_FAILED(MFCreateEventQueue(&queue_));
        stream_.Attach(new (std::nothrow) MediaStream());
        if (!stream_) return E_OUTOFMEMORY;
        RETURN_IF_FAILED(stream_->Initialize(this));
        IMFStreamDescriptor *desc = stream_->Descriptor();
        RETURN_IF_FAILED(MFCreatePresentationDescriptor(1, &desc, &pd_));
        RETURN_IF_FAILED(pd_->SelectStream(0));
        return S_OK;
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaSource) ||
            riid == __uuidof(IMFMediaSourceEx))
            *ppv = static_cast<IMFMediaSourceEx *>(this);
        else if (riid == __uuidof(IMFGetService))
            *ppv = static_cast<IMFGetService *>(this);
        else if (riid == __uuidof(IKsControl))
            *ppv = static_cast<IKsControl *>(this);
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

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **ev) override {
        ComPtr<IMFMediaEventQueue> q;
        {
            std::lock_guard<std::recursive_mutex> lock(m_);
            if (shutdown_) return MF_E_SHUTDOWN;
            q = queue_;
        }
        return q->GetEvent(flags, ev);
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *state) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        return shutdown_ ? MF_E_SHUTDOWN : queue_->BeginGetEvent(cb, state);
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *result, IMFMediaEvent **ev) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        return shutdown_ ? MF_E_SHUTDOWN : queue_->EndGetEvent(result, ev);
    }
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID ext, HRESULT status, const PROPVARIANT *value) override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        return shutdown_ ? MF_E_SHUTDOWN : queue_->QueueEventParamVar(type, ext, status, value);
    }

    // IMFMediaSource
    STDMETHODIMP GetCharacteristics(DWORD *c) override {
        if (!c) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        *c = MFMEDIASOURCE_IS_LIVE;
        return S_OK;
    }
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor **pd) override {
        if (!pd) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        return pd_->Clone(pd);
    }
    STDMETHODIMP Start(IMFPresentationDescriptor *pd, const GUID *timeFormat, const PROPVARIANT *startPos) override {
        if (!pd || !startPos) return E_INVALIDARG;
        if (timeFormat && *timeFormat != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;

        PROPVARIANT start;
        PropVariantInit(&start);
        start.vt = VT_I8;
        start.hVal.QuadPart = MFGetSystemTime();

        DWORD count = 0;
        RETURN_IF_FAILED(pd->GetStreamDescriptorCount(&count));
        bool selected_any = false;
        for (DWORD i = 0; i < count; i++) {
            BOOL selected = FALSE;
            ComPtr<IMFStreamDescriptor> sd;
            DWORD id = 0;
            RETURN_IF_FAILED(pd->GetStreamDescriptorByIndex(i, &selected, &sd));
            RETURN_IF_FAILED(sd->GetStreamIdentifier(&id));
            if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
            if (selected) {
                selected_any = true;
                RETURN_IF_FAILED(queue_->QueueEventParamUnk(stream_active_ ? MEUpdatedStream : MENewStream, GUID_NULL,
                                                            S_OK, static_cast<IMFMediaStream2 *>(stream_.Get())));
                stream_active_ = true;
                RETURN_IF_FAILED(stream_->Start(&start));
            }
        }
        if (!selected_any && stream_active_) {
            stream_active_ = false;
            stream_->Stop();
        }
        return queue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &start);
    }
    STDMETHODIMP Stop() override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        if (stream_active_) {
            stream_active_ = false;
            RETURN_IF_FAILED(stream_->Stop());
        }
        return queue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
    }
    STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }   /* live source */
    STDMETHODIMP Shutdown() override {
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        shutdown_ = true;
        if (stream_) stream_->Shutdown();
        if (queue_) queue_->Shutdown();
        stream_.Reset();
        return S_OK;
    }

    // IMFMediaSourceEx
    STDMETHODIMP GetSourceAttributes(IMFAttributes **a) override {
        if (!a) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        return attrs_.CopyTo(a);
    }
    STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes **a) override {
        if (!a) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(m_);
        if (shutdown_) return MF_E_SHUTDOWN;
        if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
        *a = stream_->Attributes();
        (*a)->AddRef();
        return S_OK;
    }
    STDMETHODIMP SetD3DManager(IUnknown *) override { return S_OK; }   /* we fill system-memory samples */

    // IMFGetService
    STDMETHODIMP GetService(REFGUID, REFIID, LPVOID *) override { return MF_E_UNSUPPORTED_SERVICE; }

    KS_NO_CONTROLS

private:
    ~MediaSource() {
        if (started_mf_) MFShutdown();
    }

    LONG ref_ = 1;
    std::recursive_mutex m_;
    bool shutdown_ = false, stream_active_ = false, started_mf_ = false;
    ComPtr<IMFAttributes> attrs_;
    ComPtr<IMFMediaEventQueue> queue_;
    ComPtr<IMFPresentationDescriptor> pd_;
    ComPtr<MediaStream> stream_;
};

/* ---------------------------------------------------------------- activate */

/* Frame Server creates this (CoCreateInstance on our CLSID), sets attributes on it, then calls
   ActivateObject to get the media source. IMFAttributes is forwarded to an inner store. */
class Activate : public IMFActivate, ModuleObject {
public:
    HRESULT Initialize() { return MFCreateAttributes(&a_, 4); }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IMFAttributes) || riid == __uuidof(IMFActivate)) {
            *ppv = static_cast<IMFActivate *>(this);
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

    STDMETHODIMP ActivateObject(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        std::lock_guard<std::mutex> lock(m_);
        if (!source_) {
            ComPtr<MediaSource> s;
            s.Attach(new (std::nothrow) MediaSource());
            if (!s) return E_OUTOFMEMORY;
            RETURN_IF_FAILED(s->Initialize());
            source_ = s;
        }
        return source_->QueryInterface(riid, ppv);
    }
    STDMETHODIMP ShutdownObject() override {
        std::lock_guard<std::mutex> lock(m_);
        if (source_) source_->Shutdown();
        source_.Reset();
        return S_OK;
    }
    STDMETHODIMP DetachObject() override {
        std::lock_guard<std::mutex> lock(m_);
        source_.Reset();
        return S_OK;
    }

    // IMFAttributes, forwarded
    STDMETHODIMP GetItem(REFGUID k, PROPVARIANT *v) override { return a_->GetItem(k, v); }
    STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE *t) override { return a_->GetItemType(k, t); }
    STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL *r) override { return a_->CompareItem(k, v, r); }
    STDMETHODIMP Compare(IMFAttributes *t, MF_ATTRIBUTES_MATCH_TYPE m, BOOL *r) override { return a_->Compare(t, m, r); }
    STDMETHODIMP GetUINT32(REFGUID k, UINT32 *v) override { return a_->GetUINT32(k, v); }
    STDMETHODIMP GetUINT64(REFGUID k, UINT64 *v) override { return a_->GetUINT64(k, v); }
    STDMETHODIMP GetDouble(REFGUID k, double *v) override { return a_->GetDouble(k, v); }
    STDMETHODIMP GetGUID(REFGUID k, GUID *v) override { return a_->GetGUID(k, v); }
    STDMETHODIMP GetStringLength(REFGUID k, UINT32 *l) override { return a_->GetStringLength(k, l); }
    STDMETHODIMP GetString(REFGUID k, LPWSTR v, UINT32 n, UINT32 *l) override { return a_->GetString(k, v, n, l); }
    STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR *v, UINT32 *l) override { return a_->GetAllocatedString(k, v, l); }
    STDMETHODIMP GetBlobSize(REFGUID k, UINT32 *n) override { return a_->GetBlobSize(k, n); }
    STDMETHODIMP GetBlob(REFGUID k, UINT8 *b, UINT32 n, UINT32 *s) override { return a_->GetBlob(k, b, n, s); }
    STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8 **b, UINT32 *n) override { return a_->GetAllocatedBlob(k, b, n); }
    STDMETHODIMP GetUnknown(REFGUID k, REFIID riid, LPVOID *p) override { return a_->GetUnknown(k, riid, p); }
    STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return a_->SetItem(k, v); }
    STDMETHODIMP DeleteItem(REFGUID k) override { return a_->DeleteItem(k); }
    STDMETHODIMP DeleteAllItems() override { return a_->DeleteAllItems(); }
    STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return a_->SetUINT32(k, v); }
    STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return a_->SetUINT64(k, v); }
    STDMETHODIMP SetDouble(REFGUID k, double v) override { return a_->SetDouble(k, v); }
    STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return a_->SetGUID(k, v); }
    STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return a_->SetString(k, v); }
    STDMETHODIMP SetBlob(REFGUID k, const UINT8 *b, UINT32 n) override { return a_->SetBlob(k, b, n); }
    STDMETHODIMP SetUnknown(REFGUID k, IUnknown *p) override { return a_->SetUnknown(k, p); }
    STDMETHODIMP LockStore() override { return a_->LockStore(); }
    STDMETHODIMP UnlockStore() override { return a_->UnlockStore(); }
    STDMETHODIMP GetCount(UINT32 *n) override { return a_->GetCount(n); }
    STDMETHODIMP GetItemByIndex(UINT32 i, GUID *k, PROPVARIANT *v) override { return a_->GetItemByIndex(i, k, v); }
    STDMETHODIMP CopyAllItems(IMFAttributes *d) override { return a_->CopyAllItems(d); }

private:
    ~Activate() = default;

    LONG ref_ = 1;
    std::mutex m_;
    ComPtr<IMFAttributes> a_;
    ComPtr<MediaSource> source_;
};

} // namespace

HRESULT CreateMediaSourceActivate(REFIID riid, void **ppv) {
    auto *a = new (std::nothrow) Activate();
    if (!a) return E_OUTOFMEMORY;
    HRESULT hr = a->Initialize();
    if (SUCCEEDED(hr)) hr = a->QueryInterface(riid, ppv);
    a->Release();
    return hr;
}
