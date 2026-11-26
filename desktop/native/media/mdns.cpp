// Advertises the BubbleLink service on the local network via mDNS/DNS-SD, using Windows' own
// responder (DnsServiceRegister, Windows 10+). Phones browse for _bubblelink._tcp.
#include <windows.h>
#include <windns.h>

#include <string>

#include "bubblelink_native.h"

struct PcnMdns {
    PDNS_SERVICE_INSTANCE instance = nullptr;
    DNS_SERVICE_REGISTER_REQUEST request{};
    HANDLE done = nullptr;
    volatile DWORD status = 0;
};

namespace {

VOID WINAPI OnRegisterComplete(DWORD status, PVOID context, PDNS_SERVICE_INSTANCE instance) {
    auto* m = static_cast<PcnMdns*>(context);
    m->status = status;
    if (instance) DnsServiceFreeInstance(instance);
    SetEvent(m->done);
}

void Destroy(PcnMdns* m) {
    if (m->instance) DnsServiceFreeInstance(m->instance);
    if (m->done) CloseHandle(m->done);
    delete m;
}

}  // namespace

PCN_API HRESULT __stdcall pcn_mdns_register(const wchar_t* instanceName, uint16_t port, const wchar_t* serverId,
                                            PcnMdns** out) {
    if (!instanceName || !serverId || !out) return E_INVALIDARG;
    *out = nullptr;

    wchar_t host[256];
    DWORD hostLen = ARRAYSIZE(host);
    if (!GetComputerNameExW(ComputerNameDnsHostname, host, &hostLen)) return HRESULT_FROM_WIN32(GetLastError());

    const std::wstring service = std::wstring(instanceName) + L"._bubblelink._tcp.local";
    const std::wstring hostName = std::wstring(host) + L".local";
    PCWSTR keys[] = {L"id", L"v"};
    PCWSTR values[] = {serverId, L"2"};

    auto* m = new (std::nothrow) PcnMdns();
    if (!m) return E_OUTOFMEMORY;
    m->done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    // No explicit addresses: Windows answers for <host>.local with the interface's own address.
    m->instance = DnsServiceConstructInstance(service.c_str(), hostName.c_str(), nullptr, nullptr, port, 0, 0,
                                              ARRAYSIZE(keys), keys, values);
    if (!m->done || !m->instance) {
        Destroy(m);
        return E_OUTOFMEMORY;
    }
    m->request.Version = DNS_QUERY_REQUEST_VERSION1;
    m->request.InterfaceIndex = 0;  // all interfaces
    m->request.pServiceInstance = m->instance;
    m->request.pRegisterCompletionCallback = OnRegisterComplete;
    m->request.pQueryContext = m;
    m->request.unicastEnabled = FALSE;

    DWORD r = DnsServiceRegister(&m->request, nullptr);
    if (r != DNS_REQUEST_PENDING) {
        Destroy(m);
        return HRESULT_FROM_WIN32(r);
    }
    if (WaitForSingleObject(m->done, 5000) != WAIT_OBJECT_0) {
        // Still pending; leave it registered (the callback may fire later), report success.
        *out = m;
        return S_OK;
    }
    if (m->status != ERROR_SUCCESS) {
        HRESULT hr = HRESULT_FROM_WIN32(m->status);
        Destroy(m);
        return hr;
    }
    *out = m;
    return S_OK;
}

PCN_API void __stdcall pcn_mdns_unregister(PcnMdns* m) {
    if (!m) return;
    ResetEvent(m->done);
    if (DnsServiceDeRegister(&m->request, nullptr) == DNS_REQUEST_PENDING) WaitForSingleObject(m->done, 2000);
    Destroy(m);
}
