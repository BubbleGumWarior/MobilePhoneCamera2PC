// BubbleLinkNative.dll — media plumbing for the C# desktop app:
//   * H.264 / HEVC decoding (Windows' Media Foundation decoders on the GPU, low-latency mode)
//   * NV12 transforms, preview conversion and split-screen composition helpers
//   * the "BubbleLink" virtual camera device and publishing frames to it
//   * mDNS service announcement
// Plain C ABI so it can be P/Invoked. Functions return HRESULTs unless noted.
#pragma once

#include <stdint.h>
#include <windows.h>

#ifdef BUBBLELINK_NATIVE_EXPORTS
#define PCN_API extern "C" __declspec(dllexport)
#else
#define PCN_API extern "C" __declspec(dllimport)
#endif

// Codec ids, as in the protocol's CODEC_CONFIG message.
#define PCN_CODEC_H264 1
#define PCN_CODEC_HEVC 2

typedef struct PcnDecoder PcnDecoder;
typedef struct PcnCameraFeed PcnCameraFeed;

// ---- decoder ----
// flags: PCN_DECODER_GPU to decode on the (high-performance) GPU when possible, else CPU.
// width/height are a hint (0 if unknown).
#define PCN_DECODER_GPU 1
PCN_API HRESULT __stdcall pcn_decoder_create(int32_t codec, int32_t width, int32_t height, int32_t flags,
                                             PcnDecoder** out);
PCN_API void __stdcall pcn_decoder_destroy(PcnDecoder* dec);
// 1 if the decoder runs on the GPU.
PCN_API int32_t __stdcall pcn_decoder_is_hardware(PcnDecoder* dec);
// Name of the GPU used for decoding ("" for CPU decoding).
PCN_API void __stdcall pcn_decoder_adapter(PcnDecoder* dec, wchar_t* name, int32_t capacity);
// Diagnostics: microseconds spent decoding vs. copying frames out since the last call.
PCN_API void __stdcall pcn_decoder_take_timing(PcnDecoder* dec, int64_t* decodeUs, int64_t* copyUs);
// Bitmask of decodable codecs on this PC: bit 0 = H.264, bit 1 = HEVC.
PCN_API int32_t __stdcall pcn_decoder_supported_codecs(void);
// Feeds one Annex-B access unit (parameter sets may be prepended). Decoded frames are queued.
PCN_API HRESULT __stdcall pcn_decoder_decode(PcnDecoder* dec, const uint8_t* data, int32_t size, int64_t ptsUs);
// Pops the oldest decoded frame as tightly packed NV12 (width*height*3/2 bytes).
// S_OK = frame returned, S_FALSE = no frame ready, HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) =
// capacity too small (width/height are still filled in).
PCN_API HRESULT __stdcall pcn_decoder_get_frame(PcnDecoder* dec, uint8_t* nv12, int32_t capacity, int32_t* width,
                                                int32_t* height, int64_t* ptsUs);
// Discards queued input/output, e.g. before a new CODEC_CONFIG.
PCN_API HRESULT __stdcall pcn_decoder_flush(PcnDecoder* dec);

// ---- frame transforms ----
// Rotates clockwise by 0/90/180/270 and optionally mirrors horizontally (after rotating).
// dst must hold width*height*3/2 bytes; 90/270 produce a height x width frame.
PCN_API HRESULT __stdcall pcn_nv12_transform(const uint8_t* src, int32_t width, int32_t height, int32_t rotation,
                                             int32_t mirror, uint8_t* dst, int32_t* outWidth, int32_t* outHeight);

// ---- color conversion ----
// BT.601 limited range NV12 -> BGRA (alpha 255). width and height must be even.
PCN_API void __stdcall pcn_nv12_to_bgra(const uint8_t* nv12, int32_t width, int32_t height, uint8_t* bgra,
                                        int32_t bgraStride);
// Same at 1/factor size: output (width/factor) x (height/factor).
PCN_API void __stdcall pcn_nv12_to_bgra_scaled(const uint8_t* nv12, int32_t width, int32_t height, int32_t factor,
                                               uint8_t* bgra, int32_t bgraStride);

// ---- split-screen composition ----
PCN_API void __stdcall pcn_nv12_fill(uint8_t* canvas, int32_t canvasWidth, int32_t canvasHeight, int32_t x, int32_t y,
                                     int32_t w, int32_t h, uint8_t Y, uint8_t U, uint8_t V);
// Scales src to fit (aspect kept, centred) inside the rectangle of the canvas.
PCN_API void __stdcall pcn_nv12_blit_fit(const uint8_t* src, int32_t srcWidth, int32_t srcHeight, uint8_t* canvas,
                                         int32_t canvasWidth, int32_t canvasHeight, int32_t x, int32_t y, int32_t w,
                                         int32_t h);

// ---- virtual camera device ----
typedef struct PcnVirtualCamera PcnVirtualCamera;
// Registers the "BubbleLink" camera with Windows for as long as the handle lives.
// REGDB_E_CLASSNOTREG (0x80040154) or similar means the camera DLL isn't installed.
PCN_API HRESULT __stdcall pcn_vcam_create(PcnVirtualCamera** out);
PCN_API void __stdcall pcn_vcam_destroy(PcnVirtualCamera* camera);

// ---- network discovery ----
typedef struct PcnMdns PcnMdns;
// Advertises "<instanceName>._bubblelink._tcp.local" on `port` with TXT id=<serverId>, v=2.
PCN_API HRESULT __stdcall pcn_mdns_register(const wchar_t* instanceName, uint16_t port, const wchar_t* serverId,
                                            PcnMdns** out);
PCN_API void __stdcall pcn_mdns_unregister(PcnMdns* mdns);

// ---- virtual camera feed ----
PCN_API HRESULT __stdcall pcn_camfeed_create(PcnCameraFeed** out);
PCN_API void __stdcall pcn_camfeed_destroy(PcnCameraFeed* feed);
// Publishes a frame (any size up to 3840x2160; larger is shrunk). The camera scales it to the
// format the consuming app picked.
// S_OK = published, S_FALSE = no app is using the camera right now (nothing to publish to).
PCN_API HRESULT __stdcall pcn_camfeed_publish(PcnCameraFeed* feed, const uint8_t* nv12, int32_t width, int32_t height);
