#include "orchard/file_drag.hpp"

#include <shlobj.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <cstring>
#include <new>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace orchard::compositor {

namespace {

HGLOBAL dup_hglobal(HGLOBAL src) {
    const SIZE_T n = GlobalSize(src);
    HGLOBAL dst = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!dst) return nullptr;
    const void* s = GlobalLock(src);
    void* d = GlobalLock(dst);
    if (s && d) std::memcpy(d, s, n);
    if (s) GlobalUnlock(src);
    if (d) GlobalUnlock(dst);
    if (!s || !d) { GlobalFree(dst); return nullptr; }
    return dst;
}

HGLOBAL make_hdrop(const std::vector<std::wstring>& paths) {
    size_t chars = 1;   // the final extra NUL
    for (const auto& p : paths) chars += p.size() + 1;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    if (!h) return nullptr;
    auto* df = static_cast<DROPFILES*>(GlobalLock(h));
    if (!df) { GlobalFree(h); return nullptr; }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    auto* w = reinterpret_cast<wchar_t*>(reinterpret_cast<char*>(df) + sizeof(DROPFILES));
    for (const auto& p : paths) {
        std::memcpy(w, p.c_str(), p.size() * sizeof(wchar_t));
        w += p.size() + 1;
    }
    GlobalUnlock(h);
    return h;
}

HGLOBAL make_dword(DWORD v) {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!h) return nullptr;
    if (auto* p = static_cast<DWORD*>(GlobalLock(h))) { *p = v; GlobalUnlock(h); }
    return h;
}

class HdropDataObject final : public IDataObject {
public:
    ~HdropDataObject() {
        for (auto& e : entries_) GlobalFree(e.h);
    }
    bool add(CLIPFORMAT cf, HGLOBAL h) {
        if (!h) return false;
        for (auto& e : entries_)
            if (e.cf == cf) { GlobalFree(e.h); e.h = h; return true; }
        entries_.push_back({cf, h});
        return true;
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) { *ppv = static_cast<IDataObject*>(this); AddRef(); return S_OK; }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = InterlockedDecrement(&refs_);
        if (r == 0) delete this;
        return r;
    }

    // IDataObject
    STDMETHODIMP GetData(FORMATETC* fe, STGMEDIUM* medium) override {
        if (!fe || !medium) return E_INVALIDARG;
        std::memset(medium, 0, sizeof(*medium));
        const Entry* e = find(fe);
        if (!e) return DV_E_FORMATETC;
        HGLOBAL h = dup_hglobal(e->h);
        if (!h) return E_OUTOFMEMORY;
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = h;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }
    STDMETHODIMP GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryGetData(FORMATETC* fe) override {
        if (!fe) return E_INVALIDARG;
        return find(fe) ? S_OK : DV_E_FORMATETC;
    }
    STDMETHODIMP GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out) out->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    STDMETHODIMP SetData(FORMATETC* fe, STGMEDIUM* medium, BOOL release) override {
        if (!fe || !medium) return E_INVALIDARG;
        if (fe->tymed != TYMED_HGLOBAL || medium->tymed != TYMED_HGLOBAL || !medium->hGlobal) return E_NOTIMPL;
        // Always a copy of our own; with `release` the caller's medium is ours to free.
        HGLOBAL h = dup_hglobal(medium->hGlobal);
        if (!h) return E_OUTOFMEMORY;
        add(fe->cfFormat, h);
        if (release) ReleaseStgMedium(medium);
        return S_OK;
    }
    STDMETHODIMP EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        std::vector<FORMATETC> list;
        for (const auto& e : entries_) list.push_back({e.cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL});
        return SHCreateStdEnumFmtEtc(static_cast<UINT>(list.size()), list.data(), out);
    }
    STDMETHODIMP DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    STDMETHODIMP DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    STDMETHODIMP EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    struct Entry { CLIPFORMAT cf; HGLOBAL h; };
    const Entry* find(const FORMATETC* fe) const {
        if (!(fe->tymed & TYMED_HGLOBAL) || fe->dwAspect != DVASPECT_CONTENT) return nullptr;
        for (const auto& e : entries_) if (e.cf == fe->cfFormat) return &e;
        return nullptr;
    }
    LONG refs_ = 1;
    std::vector<Entry> entries_;
};

CLIPFORMAT preferred_effect_format() {
    return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
}

} // namespace

HRESULT make_hdrop_data_object(const std::vector<std::wstring>& paths, IDataObject** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (paths.empty()) return E_INVALIDARG;
    auto* obj = new (std::nothrow) HdropDataObject();
    if (!obj) return E_OUTOFMEMORY;
    if (!obj->add(CF_HDROP, make_hdrop(paths)) || !obj->add(preferred_effect_format(), make_dword(DROPEFFECT_COPY))) {
        obj->Release();
        return E_OUTOFMEMORY;
    }
    *out = obj;
    return S_OK;
}

bool drop_is_own_drag(const std::vector<std::wstring>& dropped, const std::vector<std::wstring>& offered,
                      unsigned long long ended_ms_ago) {
    if (dropped.empty() || offered.empty() || ended_ms_ago > 10000) return false;
    for (const auto& d : dropped) {
        bool found = false;
        for (const auto& o : offered)
            if (CompareStringOrdinal(d.c_str(), -1, o.c_str(), -1, TRUE) == CSTR_EQUAL) { found = true; break; }
        if (!found) return false;
    }
    return true;
}

HRESULT create_file_data_object(const std::vector<std::wstring>& paths, IDataObject** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (paths.empty()) return E_INVALIDARG;
    std::vector<PIDLIST_ABSOLUTE> ids;
    bool ok = true;
    for (const auto& p : paths) {
        PIDLIST_ABSOLUTE id = nullptr;
        if (FAILED(SHParseDisplayName(p.c_str(), nullptr, &id, 0, nullptr)) || !id) { ok = false; break; }
        ids.push_back(id);
    }
    IDataObject* data = nullptr;
    if (ok) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(SHCreateShellItemArrayFromIDLists(static_cast<UINT>(ids.size()),
                                                        const_cast<PCIDLIST_ABSOLUTE_ARRAY>(reinterpret_cast<PIDLIST_ABSOLUTE*>(ids.data())),
                                                        &items))) {
            if (FAILED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) data = nullptr;
            items->Release();
        }
    }
    for (auto id : ids) CoTaskMemFree(id);
    if (!data) return make_hdrop_data_object(paths, out);
    // Copy, never move: a file offered in place is the user's own Windows file.
    FORMATETC fe{preferred_effect_format(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = make_dword(DROPEFFECT_COPY);
    if (medium.hGlobal && FAILED(data->SetData(&fe, &medium, TRUE))) GlobalFree(medium.hGlobal);
    *out = data;
    return S_OK;
}

} // namespace orchard::compositor
