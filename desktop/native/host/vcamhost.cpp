// vcamhost: developer tool for the BubbleLink virtual camera.
//
//   vcamhost start [--feed] [--seconds N]   create the "BubbleLink" camera (lives while this runs);
//                                            --feed also publishes a test feed via shared memory
//   vcamhost capture <outdir> [--frames N] [--format WxH@FPS]
//                                            open "BubbleLink" like a normal app would, measure fps,
//                                            save the last frame as capture.bmp
//   vcamhost selftest <dll> <outdir>        load the DLL in-process (no registration needed),
//                                            pull frames through a source reader, test the feed path
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mfreadwrite.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "nv12_draw.h"
#include "bubblelink_shared.h"

using Microsoft::WRL::ComPtr;
using namespace bubblelink;

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        HRESULT hr_ = (expr);                                                               \
        if (FAILED(hr_)) {                                                                  \
            fwprintf(stderr, L"FAILED 0x%08X at %hs:%d\n  %hs\n", (unsigned)hr_, __FILE__, __LINE__, #expr); \
            return 1;                                                                       \
        }                                                                                   \
    } while (0)

namespace {

std::atomic<bool> g_stop{false};
// The test feed publishes 1080p30 frames.
constexpr uint32_t kWidth = 1920, kHeight = 1080, kFps = 30, kFrameBytes = kWidth * kHeight * 3 / 2;
constexpr DWORD kFirstVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

BOOL WINAPI OnCtrl(DWORD) {
    g_stop = true;
    return TRUE;
}

// ---------- test feed (stand-in for the desktop app) ----------

void DrawHostFrame(std::vector<uint8_t>& f, uint64_t n) {
    const int w = kWidth, h = kHeight;
    int phase = static_cast<int>(n % 180);
    int r = phase < 60 ? 200 : 40, g = (phase >= 60 && phase < 120) ? 160 : 40, b = phase >= 120 ? 200 : 60;
    nv12::FillRect(f.data(), w, h, 0, 0, w, h, nv12::FromRgb(r, g, b));
    nv12::DrawTextCentered(f.data(), w, h, 380, 20, "HOST FEED", nv12::FromRgb(255, 255, 255));
    char counter[32];
    snprintf(counter, sizeof(counter), "%llu", static_cast<unsigned long long>(n));
    nv12::DrawTextCentered(f.data(), w, h, 620, 12, counter, nv12::FromRgb(255, 255, 255));
}

SharedHeader* OpenSection(HANDLE* outHandle) {
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kGlobalSectionName);
    if (!h) h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kLocalSectionName);
    if (!h) return nullptr;
    auto* header = static_cast<SharedHeader*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, kSectionBytes));
    if (!header) {
        CloseHandle(h);
        return nullptr;
    }
    *outHandle = h;
    return header;
}

// Publishes 30 fps frames until stop is set. The section only exists once the camera is
// being used, so keep retrying until it appears.
void FeedLoop(std::atomic<bool>& stop, bool verbose) {
    std::vector<uint8_t> frame(kFrameBytes);
    HANDLE section = nullptr;
    SharedHeader* header = nullptr;
    uint64_t n = 0;
    auto next = std::chrono::steady_clock::now();
    while (!stop) {
        if (!header) {
            header = OpenSection(&section);
            if (!header) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            if (verbose) wprintf(L"feed: connected to shared memory\n");
        }
        DrawHostFrame(frame, n++);
        PublishFrame(header, frame.data(), kWidth, kHeight);
        if (verbose && n % 150 == 0)
            wprintf(L"feed: written %lld, camera read %lld\n", header->framesWritten, header->framesRead);
        next += std::chrono::microseconds(1'000'000 / kFps);
        std::this_thread::sleep_until(next);
    }
    if (header) UnmapViewOfFile(header);
    if (section) CloseHandle(section);
}

// ---------- frame reading helpers ----------

bool SaveNv12AsBmp(const std::wstring& path, const uint8_t* nv12, int w, int h) {
    const int rowBytes = (w * 3 + 3) & ~3;
    std::vector<uint8_t> pixels(static_cast<size_t>(rowBytes) * h);
    const uint8_t* uv = nv12 + w * h;
    for (int y = 0; y < h; ++y) {
        uint8_t* dst = pixels.data() + static_cast<size_t>(h - 1 - y) * rowBytes;  // bottom-up
        for (int x = 0; x < w; ++x) {
            int Y = nv12[y * w + x] - 16, U = uv[(y / 2) * w + (x & ~1)] - 128, V = uv[(y / 2) * w + (x & ~1) + 1] - 128;
            auto c = [](int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
            dst[x * 3 + 0] = c((298 * Y + 516 * U + 128) >> 8);
            dst[x * 3 + 1] = c((298 * Y - 100 * U - 208 * V + 128) >> 8);
            dst[x * 3 + 2] = c((298 * Y + 409 * V + 128) >> 8);
        }
    }
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih);
    ih.biWidth = w;
    ih.biHeight = h;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biSizeImage = static_cast<DWORD>(pixels.size());
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0) f = nullptr;
    if (!f) return false;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    fwrite(pixels.data(), 1, pixels.size(), f);
    fclose(f);
    return true;
}

// Copies a sample's NV12 payload into a tightly packed buffer, honoring the buffer pitch.
HRESULT CopySample(IMFSample* sample, int w, int h, std::vector<uint8_t>& out) {
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr = sample->ConvertToContiguousBuffer(&buffer);
    if (FAILED(hr)) return hr;
    out.resize(static_cast<size_t>(w) * h * 3 / 2);
    ComPtr<IMF2DBuffer> buffer2d;
    BYTE* data = nullptr;
    LONG pitch = w;
    bool locked2d = SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&data, &pitch));
    if (!locked2d) {
        hr = buffer->Lock(&data, nullptr, nullptr);
        if (FAILED(hr)) return hr;
    }
    for (int row = 0; row < h * 3 / 2; ++row) memcpy(out.data() + row * w, data + row * pitch, w);
    if (locked2d) buffer2d->Unlock2D(); else buffer->Unlock();
    return S_OK;
}

// Reads `count` frames, prints timing, keeps the last frame in `last`.
int ReadFrames(IMFSourceReader* reader, int count, int w, int h, std::vector<uint8_t>& last, const wchar_t* label) {
    int got = 0;
    auto t0 = std::chrono::steady_clock::now();
    LONGLONG firstTs = -1, lastTs = 0;
    while (got < count) {
        DWORD stream = 0, flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        CHECK(reader->ReadSample(kFirstVideo, 0, &stream, &flags, &ts, &sample));
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) {
            fwprintf(stderr, L"%s: reader stopped, flags=0x%X\n", label, flags);
            return 1;
        }
        if (!sample) continue;
        if (firstTs < 0) firstTs = ts;
        lastTs = ts;
        ++got;
        CHECK(CopySample(sample.Get(), w, h, last));
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    wprintf(L"%s: %d frames in %.2f s = %.1f fps (sample clock span %.2f s)\n", label, got, secs, got / secs,
            (lastTs - firstTs) / 1e7);
    return 0;
}

int ConfigureReaderNv12(IMFSourceReader* reader, UINT32* w, UINT32* h) {
    ComPtr<IMFMediaType> type;
    CHECK(MFCreateMediaType(&type));
    CHECK(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    CHECK(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    CHECK(reader->SetCurrentMediaType(kFirstVideo, nullptr, type.Get()));
    ComPtr<IMFMediaType> current;
    CHECK(reader->GetCurrentMediaType(kFirstVideo, &current));
    CHECK(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, w, h));
    UINT32 num = 0, den = 0;
    MFGetAttributeRatio(current.Get(), MF_MT_FRAME_RATE, &num, &den);
    wprintf(L"reader format: NV12 %ux%u @ %u/%u\n", *w, *h, num, den);
    return 0;
}

// ---------- commands ----------

int CmdStart(bool feed, int seconds) {
    ComPtr<IMFVirtualCamera> camera;
    CHECK(MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
                                MFVirtualCameraAccess_CurrentUser, kFriendlyName, kClsidString, nullptr, 0,
                                &camera));
    CHECK(camera->Start(nullptr));
    wprintf(L"camera \"%s\" started%s; %s\n", kFriendlyName, feed ? L" with test feed" : L"",
            seconds > 0 ? L"running for the given time" : L"press Ctrl+C to remove it");
    fflush(stdout);

    std::thread feeder;
    if (feed) feeder = std::thread([] { FeedLoop(g_stop, true); });

    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!g_stop && (seconds <= 0 || std::chrono::steady_clock::now() < end))
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    g_stop = true;
    if (feeder.joinable()) feeder.join();

    camera->Remove();
    camera->Shutdown();
    wprintf(L"camera removed\n");
    return 0;
}

// Picks the camera's native media type matching WxH@FPS (as an app's format menu would).
int SelectNativeFormat(IMFSourceReader* reader, UINT32 wantW, UINT32 wantH, UINT32 wantFps) {
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> type;
        if (FAILED(reader->GetNativeMediaType(kFirstVideo, i, &type))) break;
        UINT32 w = 0, h = 0, num = 0, den = 1;
        MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
        if (w == wantW && h == wantH && den && num / den == wantFps) {
            CHECK(reader->SetCurrentMediaType(kFirstVideo, nullptr, type.Get()));
            return 0;
        }
    }
    fwprintf(stderr, L"camera doesn't offer %ux%u@%u\n", wantW, wantH, wantFps);
    return 1;
}

int CmdCapture(const std::wstring& outDir, int frames, UINT32 fw, UINT32 fh, UINT32 ffps, bool shared) {
    ComPtr<IMFAttributes> query;
    CHECK(MFCreateAttributes(&query, 1));
    CHECK(query->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID));
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    CHECK(MFEnumDeviceSources(query.Get(), &devices, &count));

    ComPtr<IMFActivate> match;
    wprintf(L"video capture devices:\n");
    for (UINT32 i = 0; i < count; ++i) {
        wchar_t* name = nullptr;
        UINT32 len = 0;
        if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len))) {
            wprintf(L"  - %s\n", name);
            // Windows appends " (Windows Virtual Camera)" to the name we register.
            if (!match && wcsncmp(name, kFriendlyName, wcslen(kFriendlyName)) == 0) match = devices[i];
            CoTaskMemFree(name);
        }
        devices[i]->Release();
    }
    CoTaskMemFree(devices);
    if (!match) {
        fwprintf(stderr, L"\"%s\" not found. Is `vcamhost start` running and the DLL registered?\n", kFriendlyName);
        return 2;
    }

    ComPtr<IMFMediaSource> source;
    CHECK(match->ActivateObject(IID_PPV_ARGS(&source)));
    ComPtr<IMFAttributes> readerAttrs;
    CHECK(MFCreateAttributes(&readerAttrs, 1));
    CHECK(readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE));
    ComPtr<IMFSourceReader> reader;
    CHECK(MFCreateSourceReaderFromMediaSource(source.Get(), readerAttrs.Get(), &reader));
    UINT32 w = 0, h = 0;
    if (shared) {
        // Like a second app joining a camera that's already running: don't change its format.
        ComPtr<IMFMediaType> current;
        CHECK(reader->GetCurrentMediaType(kFirstVideo, &current));
        CHECK(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &w, &h));
        wprintf(L"reader format (shared, unchanged): %ux%u\n", w, h);
    } else {
        if (fw && SelectNativeFormat(reader.Get(), fw, fh, ffps)) return 1;
        if (ConfigureReaderNv12(reader.Get(), &w, &h)) return 1;
    }

    std::vector<uint8_t> last;
    if (ReadFrames(reader.Get(), frames, w, h, last, L"capture")) return 1;
    std::wstring path = outDir + L"\\capture.bmp";
    if (SaveNv12AsBmp(path, last.data(), w, h)) wprintf(L"saved %s\n", path.c_str());
    reader.Reset();
    match->ShutdownObject();
    return 0;
}

int CmdSelfTest(const std::wstring& dllPath, const std::wstring& outDir) {
    HMODULE dll = LoadLibraryW(dllPath.c_str());
    if (!dll) {
        fwprintf(stderr, L"LoadLibrary failed: %lu\n", GetLastError());
        return 1;
    }
    using GetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    auto getClassObject = reinterpret_cast<GetClassObjectFn>(GetProcAddress(dll, "DllGetClassObject"));
    if (!getClassObject) {
        fwprintf(stderr, L"DllGetClassObject not exported\n");
        return 1;
    }

    {
        ComPtr<IClassFactory> factory;
        CHECK(getClassObject(CLSID_BubbleLinkSource, IID_PPV_ARGS(&factory)));
        ComPtr<IMFActivate> activate;
        CHECK(factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate)));
        ComPtr<IMFMediaSource> source;
        CHECK(activate->ActivateObject(IID_PPV_ARGS(&source)));
        wprintf(L"activated media source in-process\n");

        ComPtr<IMFSourceReader> reader;
        CHECK(MFCreateSourceReaderFromMediaSource(source.Get(), nullptr, &reader));
        UINT32 w = 0, h = 0;
        if (ConfigureReaderNv12(reader.Get(), &w, &h)) return 1;

        std::vector<uint8_t> frame;
        if (ReadFrames(reader.Get(), 60, w, h, frame, L"placeholder")) return 1;
        SaveNv12AsBmp(outDir + L"\\selftest_placeholder.bmp", frame.data(), w, h);

        std::atomic<bool> stopFeed{false};
        std::thread feeder([&] { FeedLoop(stopFeed, false); });
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        int rc = ReadFrames(reader.Get(), 60, w, h, frame, L"feed");
        stopFeed = true;
        feeder.join();
        if (rc) return rc;
        SaveNv12AsBmp(outDir + L"\\selftest_feed.bmp", frame.data(), w, h);

        // The host feed's top-left pixel is a saturated color; the placeholder's is dark slate.
        bool live = frame[0] > 40 || abs(frame[kWidth * kHeight] - 128) > 20 || abs(frame[kWidth * kHeight + 1] - 128) > 20;
        wprintf(L"feed frames reached the camera: %s\n", live ? L"YES" : L"NO");

        reader.Reset();
        source.Reset();
        CHECK(activate->ShutdownObject());
        if (!live) return 3;
    }
    wprintf(L"self test passed; frames saved to %s\n", outDir.c_str());
    return 0;
}

void Usage() {
    fwprintf(stderr,
             L"usage:\n"
             L"  vcamhost start [--feed] [--seconds N]\n"
             L"  vcamhost capture <outdir> [--frames N] [--format WxH@FPS]\n"
             L"  vcamhost selftest <dll> <outdir>\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        Usage();
        return 1;
    }
    SetConsoleCtrlHandler(OnCtrl, TRUE);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || FAILED(MFStartup(MF_VERSION))) {
        fwprintf(stderr, L"COM/Media Foundation init failed\n");
        return 1;
    }

    std::wstring cmd = argv[1];
    int rc = 1;
    if (cmd == L"start") {
        bool feed = false;
        int seconds = 0;
        for (int i = 2; i < argc; ++i) {
            if (wcscmp(argv[i], L"--feed") == 0) feed = true;
            else if (wcscmp(argv[i], L"--seconds") == 0 && i + 1 < argc) seconds = _wtoi(argv[++i]);
        }
        rc = CmdStart(feed, seconds);
    } else if (cmd == L"capture" && argc >= 3) {
        int frames = 90;
        UINT32 fw = 0, fh = 0, ffps = 0;
        bool shared = false;
        for (int i = 3; i < argc; ++i) {
            if (wcscmp(argv[i], L"--frames") == 0 && i + 1 < argc) frames = _wtoi(argv[++i]);
            else if (wcscmp(argv[i], L"--format") == 0 && i + 1 < argc) swscanf_s(argv[++i], L"%ux%u@%u", &fw, &fh, &ffps);
            else if (wcscmp(argv[i], L"--shared") == 0) shared = true;
        }
        rc = CmdCapture(argv[2], frames, fw, fh, ffps, shared);
    } else if (cmd == L"selftest" && argc >= 4) {
        rc = CmdSelfTest(argv[2], argv[3]);
    } else {
        Usage();
    }

    MFShutdown();
    CoUninitialize();
    return rc;
}
