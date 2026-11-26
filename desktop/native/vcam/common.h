#pragma once

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <mfvirtualcamera.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <wrl/client.h>

#include <atomic>

using Microsoft::WRL::ComPtr;

// Live COM objects + server locks, for DllCanUnloadNow.
extern std::atomic<long> g_dllRefs;

struct DllRef {
    DllRef() { ++g_dllRefs; }
    ~DllRef() { --g_dllRefs; }
    DllRef(const DllRef&) { ++g_dllRefs; }
};

// IKsControl's IID, spelled out to avoid depending on ksproxy's GUID definitions.
inline constexpr GUID kIID_IKsControl = {0x28F54685, 0x06FD, 0x11D2, {0xB2, 0x7A, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};

#define RETURN_IF_FAILED(expr)            \
    do {                                  \
        HRESULT hr_ = (expr);             \
        if (FAILED(hr_)) return hr_;      \
    } while (0)
