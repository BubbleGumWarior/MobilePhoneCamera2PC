// COM server entry points for BubbleLinkVCam.dll.
#include <initguid.h>  // define (selectany) the MF/KS GUIDs used by this DLL in this one unit

#include "Activator.h"
#include "bubblelink_shared.h"

#include <string>

std::atomic<long> g_dllRefs{0};

namespace {

HMODULE g_module = nullptr;

class ClassFactory final : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++m_refs; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --m_refs;
        if (n == 0) delete this;
        return n;
    }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        ComPtr<Activator> activator;
        activator.Attach(new (std::nothrow) Activator());
        if (!activator) return E_OUTOFMEMORY;
        RETURN_IF_FAILED(activator->Initialize());
        return activator->QueryInterface(riid, ppv);
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock) ++g_dllRefs; else --g_dllRefs;
        return S_OK;
    }

private:
    std::atomic<ULONG> m_refs{1};
    DllRef m_dllRef;
};

std::wstring ClsidKeyPath() { return std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + bubblelink::kClsidString; }

HRESULT SetRegString(HKEY key, const wchar_t* name, const std::wstring& value) {
    LSTATUS s = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                               static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    return HRESULT_FROM_WIN32(s);
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (clsid != bubblelink::CLSID_BubbleLinkSource) return CLASS_E_CLASSNOTAVAILABLE;
    ComPtr<ClassFactory> factory;
    factory.Attach(new (std::nothrow) ClassFactory());
    if (!factory) return E_OUTOFMEMORY;
    return factory->QueryInterface(riid, ppv);
}

STDAPI DllCanUnloadNow() { return g_dllRefs == 0 ? S_OK : S_FALSE; }

// Registers under HKLM (Frame Server runs as a service and cannot see per-user HKCU
// registrations), so this needs an elevated regsvr32.
STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    DWORD len = GetModuleFileNameW(g_module, path, MAX_PATH);
    if (len == 0 || len == MAX_PATH) return E_FAIL;

    HKEY clsidKey = nullptr, inproc = nullptr;
    LSTATUS s = RegCreateKeyExW(HKEY_LOCAL_MACHINE, ClsidKeyPath().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr,
                                &clsidKey, nullptr);
    if (s != ERROR_SUCCESS) return HRESULT_FROM_WIN32(s);
    HRESULT hr = SetRegString(clsidKey, nullptr, L"BubbleLink Virtual Camera Source");
    if (SUCCEEDED(hr)) {
        s = RegCreateKeyExW(clsidKey, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &inproc, nullptr);
        hr = HRESULT_FROM_WIN32(s);
    }
    if (SUCCEEDED(hr)) hr = SetRegString(inproc, nullptr, path);
    if (SUCCEEDED(hr)) hr = SetRegString(inproc, L"ThreadingModel", L"Both");
    if (inproc) RegCloseKey(inproc);
    RegCloseKey(clsidKey);
    return hr;
}

STDAPI DllUnregisterServer() {
    LSTATUS s = RegDeleteTreeW(HKEY_LOCAL_MACHINE, ClsidKeyPath().c_str());
    return (s == ERROR_SUCCESS || s == ERROR_FILE_NOT_FOUND) ? S_OK : HRESULT_FROM_WIN32(s);
}
