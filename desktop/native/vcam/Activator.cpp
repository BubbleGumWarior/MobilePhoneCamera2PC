#include "Activator.h"

#include "bubblelink_shared.h"

HRESULT Activator::Initialize() {
    RETURN_IF_FAILED(MFCreateAttributes(&m_attrs, 4));
    // Lets apps see this camera alongside physical ones (same as Microsoft's sample).
    RETURN_IF_FAILED(m_attrs->SetUINT32(MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES, 1));
    RETURN_IF_FAILED(m_attrs->SetGUID(MFT_TRANSFORM_CLSID_Attribute, bubblelink::CLSID_BubbleLinkSource));
    return S_OK;
}

STDMETHODIMP Activator::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == __uuidof(IMFAttributes) || riid == __uuidof(IMFActivate)) {
        *ppv = static_cast<IMFActivate*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) Activator::Release() {
    ULONG n = --m_refs;
    if (n == 0) delete this;
    return n;
}

STDMETHODIMP Activator::ActivateObject(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    std::lock_guard lk(m_lock);
    if (!m_source) {
        ComPtr<MediaSource> source;
        source.Attach(new (std::nothrow) MediaSource());
        if (!source) return E_OUTOFMEMORY;
        RETURN_IF_FAILED(source->Initialize(m_attrs.Get()));
        m_source = source;
    }
    return m_source->QueryInterface(riid, ppv);
}

STDMETHODIMP Activator::ShutdownObject() {
    ComPtr<MediaSource> source;
    {
        std::lock_guard lk(m_lock);
        source = std::move(m_source);
    }
    if (source) source->Shutdown();
    return S_OK;
}

STDMETHODIMP Activator::DetachObject() {
    std::lock_guard lk(m_lock);
    m_source.Reset();
    return S_OK;
}
