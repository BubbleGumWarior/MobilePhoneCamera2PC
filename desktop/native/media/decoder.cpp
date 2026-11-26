// H.264 / HEVC -> NV12 using Windows' Media Foundation decoders, in low-latency mode.
// The decoder is given a Direct3D 11 device so it decodes on the GPU (DXVA); decoded frames are
// read back to system memory as tightly packed NV12. Falls back to CPU decoding if the decoder
// isn't D3D11-aware or the device can't be created.
#include <initguid.h>  // CODECAPI_AVLowLatencyMode, CLSID_MSH264DecoderMFT

#include <windows.h>
#include <codecapi.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <deque>
#include <mutex>
#include <vector>

#include "bubblelink_native.h"

using Microsoft::WRL::ComPtr;

namespace {

struct Frame {
    std::vector<uint8_t> data;
    int32_t width = 0, height = 0;
    int64_t ptsUs = 0;
};

constexpr size_t kMaxQueuedFrames = 4;

#define RETURN_IF_FAILED(expr)       \
    do {                             \
        HRESULT hr_ = (expr);        \
        if (FAILED(hr_)) return hr_; \
    } while (0)

const GUID& SubtypeFor(int32_t codec) { return codec == PCN_CODEC_HEVC ? MFVideoFormat_HEVC : MFVideoFormat_H264; }

// Finds a synchronous decoder MFT for the codec (hardware ones are async and need a different
// driving model; the sync Microsoft decoders use the GPU anyway once given a D3D device).
HRESULT FindDecoder(int32_t codec, IMFTransform** out) {
    if (codec == PCN_CODEC_H264)
        return CoCreateInstance(CLSID_MSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(out));
    MFT_REGISTER_TYPE_INFO input{MFMediaType_Video, SubtypeFor(codec)};
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    RETURN_IF_FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                               MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER, &input,
                               nullptr, &activates, &count));
    HRESULT hr = MF_E_TOPO_CODEC_NOT_FOUND;
    for (UINT32 i = 0; i < count; ++i) {
        if (hr == MF_E_TOPO_CODEC_NOT_FOUND || FAILED(hr)) hr = activates[i]->ActivateObject(IID_PPV_ARGS(out));
        activates[i]->Release();
    }
    CoTaskMemFree(activates);
    return hr;
}

}  // namespace

struct PcnDecoder {
    int32_t codec = PCN_CODEC_H264;
    ComPtr<IMFTransform> mft;
    ComPtr<ID3D11Device> device;
    ComPtr<IMFDXGIDeviceManager> deviceManager;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D10Multithread> multithread;
    // GPU readback pipeline: decoded frames are copied into a ring of CPU-readable textures and
    // read one frame later, so the GPU decodes the next frame while we wait for the previous one.
    static constexpr int kStagingRing = 2;
    ComPtr<ID3D11Texture2D> staging[kStagingRing];
    struct Pending { int slot; LONGLONG time; UINT height; };
    std::deque<Pending> pending;
    int nextStaging = 0;
    UINT resetToken = 0;
    bool hardware = false;
    wchar_t adapterName[128] = L"";
    MFT_OUTPUT_STREAM_INFO outInfo{};
    UINT32 allocWidth = 0, allocHeight = 0;     // decoder's buffer size (e.g. 1920x1088)
    UINT32 displayWidth = 0, displayHeight = 0; // visible area (e.g. 1920x1080)
    std::mutex lock;
    std::deque<Frame> ready;
    std::vector<Frame> spare;
    bool comInit = false;
    bool mfInit = false;
    // Diagnostics: time spent in the decoder vs. reading frames back (microseconds, cumulative).
    int64_t decodeUs = 0, copyUs = 0, mapWaitUs = 0;
    LARGE_INTEGER qpcFreq{};

    int64_t NowUs() const {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return t.QuadPart * 1'000'000 / qpcFreq.QuadPart;
    }

    HRESULT Init(int32_t codec, int32_t width, int32_t height, bool useGpu);
    HRESULT TryEnableGpu();
    HRESULT SelectOutputType();
    HRESULT Decode(const uint8_t* data, int32_t size, int64_t ptsUs);
    HRESULT Drain();
    HRESULT CopyOut(IMFSample* sample);
    HRESULT CopyOutGpu(IMFDXGIBuffer* dxgi, LONGLONG time);
    HRESULT ReadStaging(const Pending& p);
    void StoreFrame(const BYTE* src, size_t pitch, size_t uvOffset, LONGLONG time);
    ~PcnDecoder() {
        if (mft) mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
        mft.Reset();
        for (auto& t : staging) t.Reset();
        context.Reset();
        multithread.Reset();
        deviceManager.Reset();
        device.Reset();
        if (mfInit) MFShutdown();
        if (comInit) CoUninitialize();
    }
};

HRESULT PcnDecoder::Init(int32_t codecId, int32_t width, int32_t height, bool useGpu) {
    codec = codecId;
    QueryPerformanceFrequency(&qpcFreq);
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    comInit = SUCCEEDED(hr);  // RPC_E_CHANGED_MODE is fine: COM is already initialized
    RETURN_IF_FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    mfInit = true;

    RETURN_IF_FAILED(FindDecoder(codec, &mft));
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft->GetAttributes(&attrs))) attrs->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE);
    if (useGpu) hardware = SUCCEEDED(TryEnableGpu());

    ComPtr<IMFMediaType> in;
    RETURN_IF_FAILED(MFCreateMediaType(&in));
    RETURN_IF_FAILED(in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    RETURN_IF_FAILED(in->SetGUID(MF_MT_SUBTYPE, SubtypeFor(codec)));
    RETURN_IF_FAILED(in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    if (width > 0 && height > 0) MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, width, height);
    RETURN_IF_FAILED(mft->SetInputType(0, in.Get(), 0));
    RETURN_IF_FAILED(SelectOutputType());

    RETURN_IF_FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    RETURN_IF_FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    return S_OK;
}

HRESULT PcnDecoder::TryEnableGpu() {
    ComPtr<IMFAttributes> attrs;
    RETURN_IF_FAILED(mft->GetAttributes(&attrs));
    if (MFGetAttributeUINT32(attrs.Get(), MF_SA_D3D11_AWARE, FALSE) == FALSE) return E_NOTIMPL;

    // Use the most capable GPU (on a desktop with integrated graphics too, the default adapter
    // may be the weaker one).
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> adapter;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    if (adapter) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        wcsncpy_s(adapterName, desc.Description, _TRUNCATE);
    }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    RETURN_IF_FAILED(D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                       D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                       ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, nullptr));
    RETURN_IF_FAILED(device.As(&multithread));
    multithread->SetMultithreadProtected(TRUE);
    device->GetImmediateContext(&context);
    RETURN_IF_FAILED(MFCreateDXGIDeviceManager(&resetToken, &deviceManager));
    RETURN_IF_FAILED(deviceManager->ResetDevice(device.Get(), resetToken));
    HRESULT hr = mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(deviceManager.Get()));
    if (FAILED(hr)) {
        deviceManager.Reset();
        device.Reset();
    }
    return hr;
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
        const int64_t t0 = NowUs();
        HRESULT hr = mft->ProcessOutput(0, 1, &out, &status);
        decodeUs += NowUs() - t0;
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
        const int64_t t1 = NowUs();
        hr = out.pSample ? CopyOut(out.pSample) : S_OK;
        copyUs += NowUs() - t1;
        if (mftAllocates && out.pSample) out.pSample->Release();  // return it to the decoder's pool
        RETURN_IF_FAILED(hr);
    }
}

HRESULT PcnDecoder::CopyOut(IMFSample* sample) {
    ComPtr<IMFMediaBuffer> buffer;
    RETURN_IF_FAILED(sample->GetBufferByIndex(0, &buffer));
    LONGLONG time = 0;
    sample->GetSampleTime(&time);

    // GPU frame: copy it into our reusable staging texture and map that. (Locking the MF buffer
    // instead makes Media Foundation allocate a fresh staging copy for every frame: ~25 ms at 4K.)
    ComPtr<IMFDXGIBuffer> dxgi;
    if (hardware && context && SUCCEEDED(buffer.As(&dxgi))) return CopyOutGpu(dxgi.Get(), time);

    BYTE* src = nullptr;
    LONG pitch = static_cast<LONG>(allocWidth);
    ComPtr<IMF2DBuffer> buffer2d;
    bool locked2d = SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&src, &pitch));
    if (!locked2d) RETURN_IF_FAILED(buffer->Lock(&src, nullptr, nullptr));
    StoreFrame(src, static_cast<size_t>(pitch), static_cast<size_t>(pitch) * allocHeight, time);
    if (locked2d) buffer2d->Unlock2D(); else buffer->Unlock();
    return S_OK;
}

HRESULT PcnDecoder::CopyOutGpu(IMFDXGIBuffer* dxgi, LONGLONG time) {
    ComPtr<ID3D11Texture2D> texture;
    RETURN_IF_FAILED(dxgi->GetResource(IID_PPV_ARGS(&texture)));
    UINT subresource = 0;
    RETURN_IF_FAILED(dxgi->GetSubresourceIndex(&subresource));
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);

    const int slot = nextStaging;
    nextStaging = (nextStaging + 1) % kStagingRing;
    D3D11_TEXTURE2D_DESC have{};
    if (staging[slot]) staging[slot]->GetDesc(&have);
    if (!staging[slot] || have.Width != desc.Width || have.Height != desc.Height || have.Format != desc.Format) {
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = desc.Width;
        sd.Height = desc.Height;
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = desc.Format;  // NV12
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        staging[slot].Reset();
        RETURN_IF_FAILED(device->CreateTexture2D(&sd, nullptr, &staging[slot]));
    }

    multithread->Enter();  // the decoder uses the same device on its own threads
    context->CopySubresourceRegion(staging[slot].Get(), 0, 0, 0, 0, texture.Get(), subresource, nullptr);
    context->Flush();      // start the copy now
    multithread->Leave();
    pending.push_back({slot, time, desc.Height});

    // Read back the previous frame (normally finished by now); keep at most one in flight.
    HRESULT hr = S_OK;
    while (pending.size() >= kStagingRing && SUCCEEDED(hr)) {
        hr = ReadStaging(pending.front());
        pending.pop_front();
    }
    return hr;
}

HRESULT PcnDecoder::ReadStaging(const Pending& p) {
    multithread->Enter();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const int64_t tMap = NowUs();
    HRESULT hr = context->Map(staging[p.slot].Get(), 0, D3D11_MAP_READ, 0, &mapped);
    mapWaitUs += NowUs() - tMap;
    if (SUCCEEDED(hr)) {
        // NV12 staging layout: Y rows, then the interleaved UV rows after `height` Y rows.
        StoreFrame(static_cast<const BYTE*>(mapped.pData), mapped.RowPitch,
                   static_cast<size_t>(mapped.RowPitch) * p.height, p.time);
        context->Unmap(staging[p.slot].Get(), 0);
    }
    multithread->Leave();
    return hr;
}

void PcnDecoder::StoreFrame(const BYTE* src, size_t pitch, size_t uvOffset, LONGLONG time) {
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
    for (int y = 0; y < h; ++y) memcpy(dst + static_cast<size_t>(y) * w, src + static_cast<size_t>(y) * pitch, w);
    const BYTE* srcUv = src + uvOffset;
    for (int y = 0; y < h / 2; ++y)
        memcpy(dst + static_cast<size_t>(w) * h + static_cast<size_t>(y) * w, srcUv + static_cast<size_t>(y) * pitch, w);

    ready.push_back(std::move(frame));
    while (ready.size() > kMaxQueuedFrames) {
        spare.push_back(std::move(ready.front()));
        ready.pop_front();
    }
}

// ---- exports ----

PCN_API HRESULT __stdcall pcn_decoder_create(int32_t codec, int32_t width, int32_t height, int32_t flags,
                                             PcnDecoder** out) {
    if (!out || (codec != PCN_CODEC_H264 && codec != PCN_CODEC_HEVC)) return E_INVALIDARG;
    *out = nullptr;
    auto* dec = new (std::nothrow) PcnDecoder();
    if (!dec) return E_OUTOFMEMORY;
    HRESULT hr = dec->Init(codec, width, height, (flags & PCN_DECODER_GPU) != 0);
    if (FAILED(hr)) {
        delete dec;
        return hr;
    }
    *out = dec;
    return S_OK;
}

PCN_API void __stdcall pcn_decoder_destroy(PcnDecoder* dec) { delete dec; }

PCN_API int32_t __stdcall pcn_decoder_is_hardware(PcnDecoder* dec) { return dec && dec->hardware ? 1 : 0; }

PCN_API void __stdcall pcn_decoder_adapter(PcnDecoder* dec, wchar_t* name, int32_t capacity) {
    if (!name || capacity <= 0) return;
    wcsncpy_s(name, capacity, dec ? dec->adapterName : L"", _TRUNCATE);
}

PCN_API void __stdcall pcn_decoder_take_timing(PcnDecoder* dec, int64_t* decodeUs, int64_t* copyUs) {
    if (!dec || !decodeUs || !copyUs) return;
    *decodeUs = dec->decodeUs + dec->mapWaitUs;  // includes waiting for the GPU to finish the frame
    *copyUs = dec->copyUs - dec->mapWaitUs;       // CPU copy out of mapped memory
    dec->decodeUs = dec->copyUs = dec->mapWaitUs = 0;
}

PCN_API int32_t __stdcall pcn_decoder_supported_codecs() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int32_t mask = 0;
    if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        for (int32_t codec : {PCN_CODEC_H264, PCN_CODEC_HEVC}) {
            ComPtr<IMFTransform> mft;
            if (SUCCEEDED(FindDecoder(codec, &mft))) mask |= 1 << (codec - 1);
        }
        MFShutdown();
    }
    return mask;
}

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
    dec->pending.clear();
    std::lock_guard lk(dec->lock);
    while (!dec->ready.empty()) {
        dec->spare.push_back(std::move(dec->ready.front()));
        dec->ready.pop_front();
    }
    return hr;
}
