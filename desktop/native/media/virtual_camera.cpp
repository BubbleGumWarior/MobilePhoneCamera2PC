// Creates/removes the "BubbleLink" virtual camera device. Session lifetime: the camera exists
// while the desktop app runs, and Windows removes it if the app exits or crashes.
#include <windows.h>
#include <mfapi.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>

#include "bubblelink_native.h"
#include "bubblelink_shared.h"

using Microsoft::WRL::ComPtr;

struct PcnVirtualCamera {
    ComPtr<IMFVirtualCamera> camera;
    bool mfStarted = false;
};

PCN_API HRESULT __stdcall pcn_vcam_create(PcnVirtualCamera** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // may already be initialized; either is fine
    auto* vc = new (std::nothrow) PcnVirtualCamera();
    if (!vc) return E_OUTOFMEMORY;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (SUCCEEDED(hr)) {
        vc->mfStarted = true;
        hr = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
                                   MFVirtualCameraAccess_CurrentUser, bubblelink::kFriendlyName,
                                   bubblelink::kClsidString, nullptr, 0, &vc->camera);
    }
    if (SUCCEEDED(hr)) hr = vc->camera->Start(nullptr);
    if (FAILED(hr)) {
        pcn_vcam_destroy(vc);
        return hr;
    }
    *out = vc;
    return S_OK;
}

PCN_API void __stdcall pcn_vcam_destroy(PcnVirtualCamera* vc) {
    if (!vc) return;
    if (vc->camera) {
        vc->camera->Remove();
        vc->camera->Shutdown();
        vc->camera.Reset();
    }
    if (vc->mfStarted) MFShutdown();
    delete vc;
}
