#include "MediaStream.h"

using namespace phonecam;
using Clock = std::chrono::steady_clock;

namespace {
constexpr auto kFrameInterval = std::chrono::microseconds(1'000'000 / kFps);
constexpr LONGLONG kFrameDuration100ns = 10'000'000LL / kFps;
}  // namespace

HRESULT MediaStream::CreateMediaType(IMFMediaType** type) {
    ComPtr<IMFMediaType> t;
    RETURN_IF_FAILED(MFCreateMediaType(&t));
    RETURN_IF_FAILED(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    RETURN_IF_FAILED(t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    RETURN_IF_FAILED(MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, kWidth, kHeight));
    RETURN_IF_FAILED(MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, kFps, 1));
    RETURN_IF_FAILED(MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_SAMPLE_SIZE, kFrameBytes));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_DEFAULT_STRIDE, kWidth));
    RETURN_IF_FAILED(t->SetUINT32(MF_MT_AVG_BITRATE, kFrameBytes * 8 * kFps));
    *type = t.Detach();
    return S_OK;
}

static HRESULT SetDeviceStreamAttributes(IMFAttributes* a, DWORD streamId) {
    RETURN_IF_FAILED(a->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE));
    RETURN_IF_FAILED(a->SetUINT32(MF_DEVICESTREAM_STREAM_ID, streamId));
    RETURN_IF_FAILED(a->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1));
    RETURN_IF_FAILED(a->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color));
    return S_OK;
}

HRESULT MediaStream::Initialize(IMFMediaSource* source, DWORD streamId) {
    m_source = source;
    RETURN_IF_FAILED(MFCreateEventQueue(&m_queue));
    RETURN_IF_FAILED(MFCreateAttributes(&m_attrs, 4));
    RETURN_IF_FAILED(SetDeviceStreamAttributes(m_attrs.Get(), streamId));

    ComPtr<IMFMediaType> type;
    RETURN_IF_FAILED(CreateMediaType(&type));
    IMFMediaType* types[] = {type.Get()};
    RETURN_IF_FAILED(MFCreateStreamDescriptor(streamId, 1, types, &m_descriptor));
    ComPtr<IMFMediaTypeHandler> handler;
    RETURN_IF_FAILED(m_descriptor->GetMediaTypeHandler(&handler));
    RETURN_IF_FAILED(handler->SetCurrentMediaType(type.Get()));
    RETURN_IF_FAILED(SetDeviceStreamAttributes(m_descriptor.Get(), streamId));
    return S_OK;
}

MediaStream::~MediaStream() {
    {
        std::lock_guard lk(m_lock);
        m_quit = true;
    }
    m_cv.notify_all();
    if (m_worker.joinable()) m_worker.join();
}

HRESULT MediaStream::Start(IMFMediaType* type) {
    if (type) {
        GUID subtype{};
        UINT32 w = 0, h = 0;
        RETURN_IF_FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype));
        RETURN_IF_FAILED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h));
        if (subtype != MFVideoFormat_NV12 || w != kWidth || h != kHeight) return MF_E_INVALIDMEDIATYPE;
    }
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard lk(m_lock);
        if (m_shutdown) return MF_E_SHUTDOWN;
        m_state = MF_STREAM_STATE_RUNNING;
        m_nextFrame = Clock::now();
        if (!m_worker.joinable()) m_worker = std::thread(&MediaStream::WorkerLoop, this);
        queue = m_queue;
    }
    m_cv.notify_all();
    PROPVARIANT time;
    PropVariantInit(&time);
    time.vt = VT_I8;
    time.hVal.QuadPart = MFGetSystemTime();
    return queue->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, &time);
}

HRESULT MediaStream::Stop() {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard lk(m_lock);
        if (m_shutdown) return MF_E_SHUTDOWN;
        m_state = MF_STREAM_STATE_STOPPED;
        m_tokens.clear();
        queue = m_queue;
    }
    return queue->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
}

HRESULT MediaStream::Shutdown() {
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard lk(m_lock);
        if (m_shutdown) return S_OK;
        m_shutdown = true;
        m_quit = true;
        m_state = MF_STREAM_STATE_STOPPED;
        m_tokens.clear();
        queue = std::move(m_queue);
    }
    m_cv.notify_all();
    if (m_worker.joinable() && m_worker.get_id() != std::this_thread::get_id()) m_worker.join();
    if (queue) queue->Shutdown();
    std::lock_guard lk(m_lock);
    m_source.Reset();
    return S_OK;
}

void MediaStream::WorkerLoop() {
    std::unique_lock lk(m_lock);
    for (;;) {
        m_cv.wait(lk, [&] { return m_quit || (m_state == MF_STREAM_STATE_RUNNING && !m_tokens.empty()); });
        if (m_quit) return;

        auto now = Clock::now();
        if (now < m_nextFrame) {
            m_cv.wait_until(lk, m_nextFrame, [&] { return m_quit || m_state != MF_STREAM_STATE_RUNNING; });
            continue;  // re-check everything after waking
        }
        // Keep a steady cadence, but don't burst to catch up after a stall.
        m_nextFrame = (now - m_nextFrame > kFrameInterval) ? now + kFrameInterval : m_nextFrame + kFrameInterval;

        ComPtr<IUnknown> token = std::move(m_tokens.front());
        m_tokens.pop_front();
        ComPtr<IMFMediaEventQueue> queue = m_queue;
        lk.unlock();

        ComPtr<IMFSample> sample;
        HRESULT hr = CreateSample(token.Get(), &sample);
        if (queue) {
            if (SUCCEEDED(hr))
                queue->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
            else
                queue->QueueEventParamVar(MEError, GUID_NULL, hr, nullptr);
        }
        lk.lock();
    }
}

HRESULT MediaStream::CreateSample(IUnknown* token, IMFSample** out) {
    ComPtr<IMFMediaBuffer> buffer;
    RETURN_IF_FAILED(MFCreateMemoryBuffer(kFrameBytes, &buffer));
    BYTE* data = nullptr;
    RETURN_IF_FAILED(buffer->Lock(&data, nullptr, nullptr));
    m_frames.Fill(data);
    buffer->Unlock();
    RETURN_IF_FAILED(buffer->SetCurrentLength(kFrameBytes));

    ComPtr<IMFSample> sample;
    RETURN_IF_FAILED(MFCreateSample(&sample));
    RETURN_IF_FAILED(sample->AddBuffer(buffer.Get()));
    RETURN_IF_FAILED(sample->SetSampleTime(MFGetSystemTime()));
    RETURN_IF_FAILED(sample->SetSampleDuration(kFrameDuration100ns));
    RETURN_IF_FAILED(sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE));
    if (token) RETURN_IF_FAILED(sample->SetUnknown(MFSampleExtension_Token, token));
    *out = sample.Detach();
    return S_OK;
}

// ---- IUnknown ----

STDMETHODIMP MediaStream::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaStream) ||
        riid == __uuidof(IMFMediaStream2)) {
        *ppv = static_cast<IMFMediaStream2*>(this);
    } else if (riid == kIID_IKsControl) {
        *ppv = static_cast<IKsControl*>(this);
    } else {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) MediaStream::Release() {
    ULONG n = --m_refs;
    if (n == 0) delete this;
    return n;
}

// ---- IMFMediaEventGenerator ----

#define WITH_QUEUE(call)                                  \
    ComPtr<IMFMediaEventQueue> q;                         \
    {                                                     \
        std::lock_guard lk(m_lock);                       \
        if (m_shutdown || !m_queue) return MF_E_SHUTDOWN; \
        q = m_queue;                                      \
    }                                                     \
    return q->call

STDMETHODIMP MediaStream::BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) {
    WITH_QUEUE(BeginGetEvent(callback, state));
}
STDMETHODIMP MediaStream::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) {
    WITH_QUEUE(EndGetEvent(result, event));
}
STDMETHODIMP MediaStream::GetEvent(DWORD flags, IMFMediaEvent** event) {
    WITH_QUEUE(GetEvent(flags, event));  // must not hold the lock: this can block
}
STDMETHODIMP MediaStream::QueueEvent(MediaEventType type, REFGUID ext, HRESULT status, const PROPVARIANT* value) {
    WITH_QUEUE(QueueEventParamVar(type, ext, status, value));
}

// ---- IMFMediaStream ----

STDMETHODIMP MediaStream::GetMediaSource(IMFMediaSource** source) {
    if (!source) return E_POINTER;
    std::lock_guard lk(m_lock);
    if (m_shutdown || !m_source) return MF_E_SHUTDOWN;
    return m_source.CopyTo(source);
}

STDMETHODIMP MediaStream::GetStreamDescriptor(IMFStreamDescriptor** descriptor) {
    if (!descriptor) return E_POINTER;
    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;
    return m_descriptor.CopyTo(descriptor);
}

STDMETHODIMP MediaStream::RequestSample(IUnknown* token) {
    {
        std::lock_guard lk(m_lock);
        if (m_shutdown) return MF_E_SHUTDOWN;
        if (m_state != MF_STREAM_STATE_RUNNING) return MF_E_MEDIA_SOURCE_WRONGSTATE;
        m_tokens.emplace_back(token);
    }
    m_cv.notify_all();
    return S_OK;
}

// ---- IMFMediaStream2 ----

STDMETHODIMP MediaStream::SetStreamState(MF_STREAM_STATE state) {
    {
        std::lock_guard lk(m_lock);
        if (m_shutdown) return MF_E_SHUTDOWN;
        if (state == m_state) return S_OK;
        switch (state) {
            case MF_STREAM_STATE_RUNNING:
                m_nextFrame = Clock::now();
                if (!m_worker.joinable()) m_worker = std::thread(&MediaStream::WorkerLoop, this);
                break;
            case MF_STREAM_STATE_STOPPED:
                m_tokens.clear();
                break;
            case MF_STREAM_STATE_PAUSED:
                break;
            default:
                return MF_E_INVALID_STATE_TRANSITION;
        }
        m_state = state;
    }
    m_cv.notify_all();
    return S_OK;
}

STDMETHODIMP MediaStream::GetStreamState(MF_STREAM_STATE* state) {
    if (!state) return E_POINTER;
    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;
    *state = m_state;
    return S_OK;
}

// ---- IKsControl ----

STDMETHODIMP MediaStream::KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaStream::KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaStream::KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
