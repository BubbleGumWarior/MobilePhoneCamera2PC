#include "MediaSource.h"

namespace {
constexpr DWORD kStreamId = 0;
}

HRESULT MediaSource::Initialize(IMFAttributes* activatorAttributes) {
    RETURN_IF_FAILED(MFCreateAttributes(&m_attrs, 8));
    if (activatorAttributes) RETURN_IF_FAILED(activatorAttributes->CopyAllItems(m_attrs.Get()));
    RETURN_IF_FAILED(MFCreateEventQueue(&m_queue));

    m_stream.Attach(new (std::nothrow) MediaStream());
    if (!m_stream) return E_OUTOFMEMORY;
    RETURN_IF_FAILED(m_stream->Initialize(this, kStreamId));

    IMFStreamDescriptor* descriptors[] = {m_stream->Descriptor()};
    RETURN_IF_FAILED(MFCreatePresentationDescriptor(1, descriptors, &m_pd));
    RETURN_IF_FAILED(m_pd->SelectStream(0));
    return S_OK;
}

// ---- IUnknown ----

STDMETHODIMP MediaSource::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaSource) ||
        riid == __uuidof(IMFMediaSourceEx)) {
        *ppv = static_cast<IMFMediaSourceEx*>(this);
    } else if (riid == __uuidof(IMFGetService)) {
        *ppv = static_cast<IMFGetService*>(this);
    } else if (riid == kIID_IKsControl) {
        *ppv = static_cast<IKsControl*>(this);
    } else {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) MediaSource::Release() {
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

STDMETHODIMP MediaSource::BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) {
    WITH_QUEUE(BeginGetEvent(callback, state));
}
STDMETHODIMP MediaSource::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) {
    WITH_QUEUE(EndGetEvent(result, event));
}
STDMETHODIMP MediaSource::GetEvent(DWORD flags, IMFMediaEvent** event) {
    WITH_QUEUE(GetEvent(flags, event));
}
STDMETHODIMP MediaSource::QueueEvent(MediaEventType type, REFGUID ext, HRESULT status, const PROPVARIANT* value) {
    WITH_QUEUE(QueueEventParamVar(type, ext, status, value));
}

// ---- IMFMediaSource ----

STDMETHODIMP MediaSource::GetCharacteristics(DWORD* characteristics) {
    if (!characteristics) return E_POINTER;
    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;
    *characteristics = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
}

STDMETHODIMP MediaSource::CreatePresentationDescriptor(IMFPresentationDescriptor** pd) {
    if (!pd) return E_POINTER;
    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;
    return m_pd->Clone(pd);
}

STDMETHODIMP MediaSource::Start(IMFPresentationDescriptor* pd, const GUID* timeFormat, const PROPVARIANT* startPosition) {
    if (!pd || !startPosition) return E_POINTER;
    if (timeFormat && *timeFormat != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;

    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;

    DWORD count = 0;
    RETURN_IF_FAILED(pd->GetStreamDescriptorCount(&count));
    if (count != 1) return E_INVALIDARG;

    BOOL selected = FALSE;
    ComPtr<IMFStreamDescriptor> sd;
    RETURN_IF_FAILED(pd->GetStreamDescriptorByIndex(0, &selected, &sd));

    PROPVARIANT time;
    PropVariantInit(&time);
    time.vt = VT_I8;
    time.hVal.QuadPart = MFGetSystemTime();

    if (selected) {
        RETURN_IF_FAILED(m_pd->SelectStream(0));
        ComPtr<IMFMediaTypeHandler> handler;
        ComPtr<IMFMediaType> type;
        RETURN_IF_FAILED(sd->GetMediaTypeHandler(&handler));
        RETURN_IF_FAILED(handler->GetCurrentMediaType(&type));

        ComPtr<IUnknown> streamUnk;
        RETURN_IF_FAILED(m_stream->QueryInterface(IID_PPV_ARGS(&streamUnk)));
        RETURN_IF_FAILED(m_queue->QueueEventParamUnk(m_streamActive ? MEUpdatedStream : MENewStream, GUID_NULL,
                                                     S_OK, streamUnk.Get()));
        RETURN_IF_FAILED(m_queue->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &time));
        RETURN_IF_FAILED(m_stream->Start(type.Get()));
        m_streamActive = true;
    } else {
        RETURN_IF_FAILED(m_pd->DeselectStream(0));
        if (m_streamActive) RETURN_IF_FAILED(m_stream->Stop());
        m_streamActive = false;
        RETURN_IF_FAILED(m_queue->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &time));
    }
    return S_OK;
}

STDMETHODIMP MediaSource::Stop() {
    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;
    if (m_streamActive) RETURN_IF_FAILED(m_stream->Stop());
    m_streamActive = false;
    PROPVARIANT time;
    PropVariantInit(&time);
    time.vt = VT_I8;
    time.hVal.QuadPart = MFGetSystemTime();
    return m_queue->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, &time);
}

STDMETHODIMP MediaSource::Pause() { return MF_E_INVALID_STATE_TRANSITION; }

STDMETHODIMP MediaSource::Shutdown() {
    ComPtr<MediaStream> stream;
    ComPtr<IMFMediaEventQueue> queue;
    {
        std::lock_guard lk(m_lock);
        if (m_shutdown) return S_OK;
        m_shutdown = true;
        stream = std::move(m_stream);
        queue = std::move(m_queue);
    }
    if (stream) stream->Shutdown();
    if (queue) queue->Shutdown();
    return S_OK;
}

// ---- IMFMediaSourceEx ----

STDMETHODIMP MediaSource::GetSourceAttributes(IMFAttributes** attributes) {
    if (!attributes) return E_POINTER;
    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;
    return m_attrs.CopyTo(attributes);
}

STDMETHODIMP MediaSource::GetStreamAttributes(DWORD streamId, IMFAttributes** attributes) {
    if (!attributes) return E_POINTER;
    std::lock_guard lk(m_lock);
    if (m_shutdown) return MF_E_SHUTDOWN;
    if (streamId != kStreamId) return MF_E_INVALIDSTREAMNUMBER;
    *attributes = m_stream->Attributes();
    (*attributes)->AddRef();
    return S_OK;
}

STDMETHODIMP MediaSource::SetD3DManager(IUnknown*) { return S_OK; }  // CPU frames only

// ---- IMFGetService / IKsControl ----

STDMETHODIMP MediaSource::GetService(REFGUID, REFIID, LPVOID* ppv) {
    if (ppv) *ppv = nullptr;
    return MF_E_UNSUPPORTED_SERVICE;
}

STDMETHODIMP MediaSource::KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaSource::KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaSource::KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
