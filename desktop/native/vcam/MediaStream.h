#pragma once

#include "common.h"
#include "FrameSource.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

// The camera's single video stream. Frame Server calls RequestSample(); a worker thread
// answers each request at the configured frame rate with an NV12 sample.
class MediaStream final : public IMFMediaStream2, public IKsControl {
public:
    struct Format {
        UINT32 width, height, fps;
    };
    static const Format kFormats[];
    static const size_t kFormatCount;
    static HRESULT CreateMediaType(const Format& format, IMFMediaType** type);

    HRESULT Initialize(IMFMediaSource* source, DWORD streamId);
    HRESULT Start(IMFMediaType* type);
    HRESULT Stop();
    HRESULT Shutdown();
    IMFAttributes* Attributes() const { return m_attrs.Get(); }
    IMFStreamDescriptor* Descriptor() const { return m_descriptor.Get(); }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override { return ++m_refs; }
    STDMETHODIMP_(ULONG) Release() override;

    // IMFMediaEventGenerator
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override;
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override;
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override;
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID ext, HRESULT status, const PROPVARIANT* value) override;

    // IMFMediaStream
    STDMETHODIMP GetMediaSource(IMFMediaSource** source) override;
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** descriptor) override;
    STDMETHODIMP RequestSample(IUnknown* token) override;

    // IMFMediaStream2
    STDMETHODIMP SetStreamState(MF_STREAM_STATE state) override;
    STDMETHODIMP GetStreamState(MF_STREAM_STATE* state) override;

    // IKsControl (no custom properties)
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override;
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override;
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override;

    ~MediaStream();

private:
    void WorkerLoop();
    HRESULT CreateSample(IUnknown* token, const Format& format, IMFSample** sample);

    std::atomic<ULONG> m_refs{1};
    DllRef m_dllRef;

    std::mutex m_lock;
    std::condition_variable m_cv;
    ComPtr<IMFMediaEventQueue> m_queue;
    ComPtr<IMFAttributes> m_attrs;
    ComPtr<IMFStreamDescriptor> m_descriptor;
    ComPtr<IMFMediaSource> m_source;  // strong; released in Shutdown() to break the cycle
    MF_STREAM_STATE m_state = MF_STREAM_STATE_STOPPED;
    bool m_shutdown = false;
    bool m_quit = false;
    std::deque<ComPtr<IUnknown>> m_tokens;
    std::thread m_worker;
    std::chrono::steady_clock::time_point m_nextFrame;
    Format m_format{1920, 1080, 30};

    FrameSource m_frames;  // only touched by the worker thread
};
