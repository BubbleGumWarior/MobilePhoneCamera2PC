// PhoneCamNative.dll — media plumbing for the C# desktop app:
//   * H.264 decoding (Windows' built-in Media Foundation decoder, low-latency mode)
//   * NV12 -> BGRA conversion for the preview window
//   * publishing frames to the PhoneCam virtual camera (shared memory, see phonecam_shared.h)
// Plain C ABI so it can be P/Invoked. All functions return HRESULTs unless noted.
#pragma once

#include <stdint.h>
#include <windows.h>

#ifdef PHONECAM_NATIVE_EXPORTS
#define PCN_API extern "C" __declspec(dllexport)
#else
#define PCN_API extern "C" __declspec(dllimport)
#endif

typedef struct PcnDecoder PcnDecoder;
typedef struct PcnCameraFeed PcnCameraFeed;

// ---- H.264 decoder ----
PCN_API HRESULT __stdcall pcn_decoder_create(PcnDecoder** out);
PCN_API void __stdcall pcn_decoder_destroy(PcnDecoder* dec);
// Feeds one Annex-B access unit (SPS/PPS may be prepended). Decoded frames are queued.
PCN_API HRESULT __stdcall pcn_decoder_decode(PcnDecoder* dec, const uint8_t* data, int32_t size, int64_t ptsUs);
// Pops the oldest decoded frame as tightly packed NV12 (width*height*3/2 bytes).
// S_OK = frame returned, S_FALSE = no frame ready, E_NOT_SUFFICIENT_BUFFER = capacity too small
// (width/height are still filled in).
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

// ---- virtual camera device ----
typedef struct PcnVirtualCamera PcnVirtualCamera;
// Registers the "PhoneCam" camera with Windows for as long as the handle lives.
// REGDB_E_CLASSNOTREG (0x80040154) or similar means the camera DLL isn't installed.
PCN_API HRESULT __stdcall pcn_vcam_create(PcnVirtualCamera** out);
PCN_API void __stdcall pcn_vcam_destroy(PcnVirtualCamera* camera);

// ---- network discovery ----
typedef struct PcnMdns PcnMdns;
// Advertises "<instanceName>._phonecam._tcp.local" on `port` with TXT id=<serverId>, v=2.
PCN_API HRESULT __stdcall pcn_mdns_register(const wchar_t* instanceName, uint16_t port, const wchar_t* serverId,
                                            PcnMdns** out);
PCN_API void __stdcall pcn_mdns_unregister(PcnMdns* mdns);

// ---- virtual camera feed ----
PCN_API HRESULT __stdcall pcn_camfeed_create(PcnCameraFeed** out);
PCN_API void __stdcall pcn_camfeed_destroy(PcnCameraFeed* feed);
// Scales (letterboxed) to the camera's 1920x1080 if needed and publishes the frame.
// S_OK = published, S_FALSE = no app is using the camera right now (nothing to publish to).
PCN_API HRESULT __stdcall pcn_camfeed_publish(PcnCameraFeed* feed, const uint8_t* nv12, int32_t width, int32_t height);
