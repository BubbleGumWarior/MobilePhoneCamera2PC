// H.264 -> NV12 using the Microsoft H.264 decoder MFT, in low-latency mode.
#include <initguid.h>  // CODECAPI_AVLowLatencyMode, CLSID_MSH264DecoderMFT

#include <windows.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <deque>
#include <mutex>
#include <vector>

#include "phonecam_native.h"

using Microsoft::WRL::ComPtr;

namespace {

struct Frame {
    std::vector<uint8_t> data;
    int32_t width = 0, height = 0;
    int64_t ptsUs = 0;
};

constexpr size_t kMaxQueuedFrames = 4;

}  // namespace

struct PcnDecoder {
    ComPtr<IMFTransform> mft;
    MFT_OUTPUT_STREAM_INFO outInfo{};
    UINT32 allocWidth = 0, allocHeight = 0;     // decoder's buffer size (e.g. 1920x1088)
    UINT32 displayWidth = 0, displayHeight = 0; // visible area (e.g. 1920x1080)
    std::mutex lock;
    std::deque<Frame> ready;
    std::vector<Frame> spare;
    bool comInit = false;
    bool mfInit = false;

    HRESULT Init();
    HRESULT SelectOutputType();
    HRESULT Decode(const uint8_t* data, int32_t size, int64_t ptsUs);
    HRESULT Drain();
    HRESULT CopyOut(IMFSample* sample);
    ~PcnDecoder() {
        mft.Reset();
        if (mfInit) MFShutdown();
        if (comInit) CoUninitialize();
    }
};

#define RETURN_IF_FAILED(expr)       \
    do {                             \
        HRESULT hr_ = (expr);        \
        if (FAILED(hr_)) return hr_; \
    } while (0)

HRESULT PcnDecoder::Init() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    comInit = SUCCEEDED(hr);  // RPC_E_CHANGED_MODE is fine: COM is already initialized
    RETURN_IF_FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    mfInit = true;

    RETURN_IF_FAILED(CoCreateInstance(CLSID_MSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft)));
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft->GetAttributes(&attrs))) attrs->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE);

    ComPtr<IMFMediaType> in;
    RETURN_IF_FAILED(MFCreateMediaType(&in));
    RETURN_IF_FAILED(in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    RETURN_IF_FAILED(in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264));
    RETURN_IF_FAILED(in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    RETURN_IF_FAILED(mft->SetInputType(0, in.Get(), 0));
    RETURN_IF_FAILED(SelectOutputType());

    RETURN_IF_FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    RETURN_IF_FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    return S_OK;
}

HRESULT PcnDecoder::SelectOutputType() {
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> type;
        HRESULT hr = mft->GetOutputAvailableType(0, i, &type);
        if (hr == MF_E_NO_MORE_TYPES) return MF_E_INVALIDMEDIATYPE;
        RETURN_IF_FAILED(hr);
        GUID subtype{};
        if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFVideoFormat_NV12) continue;
        RETURN_IF_FAILED(mft->SetOutputType(0, type.Get(), 0));

        MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &allocWidth, &allocHeight);
        displayWidth = allocWidth;
        displayHeight = allocHeight;
        MFVideoArea area{};
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area),
                                    nullptr))) {
            displayWidth = static_cast<UINT32>(area.Area.cx);
            displayHeight = static_cast<UINT32>(area.Area.cy);
        }
        displayWidth &= ~1u;
        displayHeight &= ~1u;
        return mft->GetOutputStreamInfo(0, &outInfo);
    }
}

HRESULT PcnDecoder::Decode(const uint8_t* data, int32_t size, int64_t ptsUs) {
    ComPtr<IMFMediaBuffer> buffer;
    RETURN_IF_FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(size), &buffer));
    BYTE* dst = nullptr;
    RETURN_IF_FAILED(buffer->Lock(&dst, nullptr, nullptr));
    memcpy(dst, data, size);
    buffer->Unlock();
    RETURN_IF_FAILED(buffer->SetCurrentLength(static_cast<DWORD>(size)));
    ComPtr<IMFSample> sample;
    RETURN_IF_FAILED(MFCreateSample(&sample));
    RETURN_IF_FAILED(sample->AddBuffer(buffer.Get()));
    RETURN_IF_FAILED(sample->SetSampleTime(ptsUs * 10));

    HRESULT hr = mft->ProcessInput(0, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        RETURN_IF_FAILED(Drain());
        hr = mft->ProcessInput(0, sample.Get(), 0);
    }
    RETURN_IF_FAILED(hr);
    return Drain();
}

HRESULT PcnDecoder::Drain() {
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER out{};
        ComPtr<IMFSample> ours;
        const bool mftAllocates =
            (outInfo.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        if (!mftAllocates) {
            ComPtr<IMFMediaBuffer> buffer;
            RETURN_IF_FAILED(MFCreateAlignedMemoryBuffer(outInfo.cbSize, MF_16_BYTE_ALIGNMENT, &buffer));
            RETURN_IF_FAILED(MFCreateSample(&ours));
            RETURN_IF_FAILED(ours->AddBuffer(buffer.Get()));
            out.pSample = ours.Get();
        }
        DWORD status = 0;
        HRESULT hr = mft->ProcessOutput(0, 1, &out, &status);
        if (out.pEvents) out.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (mftAllocates && out.pSample) out.pSample->Release();
            RETURN_IF_FAILED(SelectOutputType());
            continue;
        }
        if (FAILED(hr)) {
            if (mftAllocates && out.pSample) out.pSample->Release();
            return hr;
        }
        hr = out.pSample ? CopyOut(out.pSample) : S_OK;
        if (mftAllocates && out.pSample) out.pSample->Release();
        RETURN_IF_FAILED(hr);
    }
}

HRESULT PcnDecoder::CopyOut(IMFSample* sample) {
    ComPtr<IMFMediaBuffer> buffer;
    RETURN_IF_FAILED(sample->ConvertToContiguousBuffer(&buffer));
    ComPtr<IMF2DBuffer> buffer2d;
    BYTE* src = nullptr;
    LONG pitch = static_cast<LONG>(allocWidth);
    const bool is2d = SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&src, &pitch));
    if (!is2d) RETURN_IF_FAILED(buffer->Lock(&src, nullptr, nullptr));

    LONGLONG time = 0;
    sample->GetSampleTime(&time);

    std::lock_guard lk(lock);
    Frame frame;
    if (!spare.empty()) {
        frame = std::move(spare.back());
        spare.pop_back();
    }
    const int w = static_cast<int>(displayWidth), h = static_cast<int>(displayHeight);
    frame.width = w;
    frame.height = h;
    frame.ptsUs = time / 10;
    frame.data.resize(static_cast<size_t>(w) * h * 3 / 2);
    uint8_t* dst = frame.data.data();
    for (int y = 0; y < h; ++y) memcpy(dst + y * w, src + y * pitch, w);
    const BYTE* srcUv = src + pitch * static_cast<LONG>(allocHeight);
    for (int y = 0; y < h / 2; ++y) memcpy(dst + w * h + y * w, srcUv + y * pitch, w);

    if (is2d) buffer2d->Unlock2D(); else buffer->Unlock();

    ready.push_back(std::move(frame));
    while (ready.size() > kMaxQueuedFrames) {
        spare.push_back(std::move(ready.front()));
        ready.pop_front();
    }
    return S_OK;
}

// ---- exports ----

PCN_API HRESULT __stdcall pcn_decoder_create(PcnDecoder** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    auto* dec = new (std::nothrow) PcnDecoder();
    if (!dec) return E_OUTOFMEMORY;
    HRESULT hr = dec->Init();
    if (FAILED(hr)) {
        delete dec;
        return hr;
    }
    *out = dec;
    return S_OK;
}

PCN_API void __stdcall pcn_decoder_destroy(PcnDecoder* dec) { delete dec; }

PCN_API HRESULT __stdcall pcn_decoder_decode(PcnDecoder* dec, const uint8_t* data, int32_t size, int64_t ptsUs) {
    if (!dec || !data || size <= 0) return E_INVALIDARG;
    return dec->Decode(data, size, ptsUs);
}

PCN_API HRESULT __stdcall pcn_decoder_get_frame(PcnDecoder* dec, uint8_t* nv12, int32_t capacity, int32_t* width,
                                                int32_t* height, int64_t* ptsUs) {
    if (!dec || !width || !height || !ptsUs) return E_INVALIDARG;
    std::lock_guard lk(dec->lock);
    if (dec->ready.empty()) return S_FALSE;
    Frame& f = dec->ready.front();
    *width = f.width;
    *height = f.height;
    *ptsUs = f.ptsUs;
    if (!nv12 || capacity < static_cast<int32_t>(f.data.size())) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    memcpy(nv12, f.data.data(), f.data.size());
    dec->spare.push_back(std::move(f));
    dec->ready.pop_front();
    return S_OK;
}

PCN_API HRESULT __stdcall pcn_decoder_flush(PcnDecoder* dec) {
    if (!dec) return E_INVALIDARG;
    HRESULT hr = dec->mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    std::lock_guard lk(dec->lock);
    while (!dec->ready.empty()) {
        dec->spare.push_back(std::move(dec->ready.front()));
        dec->ready.pop_front();
    }
    return hr;
}
