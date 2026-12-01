// Renders PDF pages with the PDF engine built into Windows 10/11 (Windows.Data.Pdf), for the
// preview pane. MinGW ships no headers for it, so the few interfaces used are declared here.
// Everything runs on a worker thread; async calls are waited on by polling their status.
#pragma once
#include <windows.h>
#include <inspectable.h>
#include <roapi.h>
#include <shcore.h>
#include <wincodec.h>
#include <winstring.h>

#include <functional>
#include <string>
#include <vector>

namespace Pdf {

struct IAsyncInfoX : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(UINT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int*) = 0;  // 0 started, 1 completed, 2 canceled, 3 error
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};
// IAsyncOperation<T> and IAsyncAction share this shape (put_Completed, get_Completed, GetResults).
struct IAsyncOpX : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(void** result) = 0;  // IAsyncAction: no argument used
};
struct IPdfDocumentStaticsX : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE LoadFromFileAsync(IInspectable* file, IAsyncOpX** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromFileWithPasswordAsync(IInspectable* file, HSTRING pw, IAsyncOpX** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromStreamAsync(IInspectable* stream, IAsyncOpX** op) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromStreamWithPasswordAsync(IInspectable* stream, HSTRING pw, IAsyncOpX** op) = 0;
};
struct IPdfDocumentX : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetPage(UINT32 index, IInspectable** page) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_PageCount(UINT32* count) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IsPasswordProtected(boolean* value) = 0;
};
struct IPdfPageX : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE RenderToStreamAsync(IInspectable* stream, IAsyncOpX** action) = 0;
};

static const IID IID_IAsyncInfoX = {0x00000036, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const IID IID_IPdfDocumentStaticsX = {0x433A0B5F, 0xC007, 0x4788, {0x90, 0xF2, 0x08, 0x14, 0x3D, 0x92, 0x25, 0x99}};
static const IID IID_IPdfDocumentX = {0xAC7EBEDD, 0x80FA, 0x4089, {0x84, 0x6E, 0x81, 0xB7, 0x7F, 0xF5, 0xA8, 0x6C}};
static const IID IID_IPdfPageX = {0x9DB4B0C8, 0x5320, 0x4CFC, {0xAD, 0x76, 0x49, 0x3F, 0xDA, 0xD0, 0xE5, 0x94}};
static const IID IID_IRandomAccessStreamX = {0x905A0FE1, 0xBC53, 0x11DF, {0x8C, 0x49, 0x00, 0x1E, 0x4F, 0xC6, 0x86, 0xDA}};

// Waits for an async operation; returns true when it completed.
inline bool Wait(IUnknown* op, DWORD timeoutMs, const std::function<bool()>& cancelled) {
    IAsyncInfoX* info = nullptr;
    if (FAILED(op->QueryInterface(IID_IAsyncInfoX, (void**)&info))) return false;
    DWORD start = GetTickCount();
    int status = 0;
    while (SUCCEEDED(info->get_Status(&status)) && status == 0) {
        if (GetTickCount() - start > timeoutMs || cancelled()) {
            info->Cancel();
            break;
        }
        Sleep(3);
    }
    info->Release();
    return status == 1;
}

struct Page {
    int index = 0, count = 0;  // page number and total pages
    int w = 0, h = 0;
    std::vector<BYTE> bgra;  // opaque
};

// Renders up to `maxPages` pages scaled to `widthPx`, calling `onPage` for each one.
// Returns false if the document could not be opened (e.g. password protected or not a PDF).
inline bool Render(const std::wstring& path, int maxPages, int widthPx, const std::function<bool()>& cancelled,
                   const std::function<void(Page&&)>& onPage) {
    bool ok = false;
    IUnknown* fileStream = nullptr;
    IPdfDocumentStaticsX* statics = nullptr;
    IAsyncOpX* loadOp = nullptr;
    IInspectable* docInsp = nullptr;
    IPdfDocumentX* doc = nullptr;
    IWICImagingFactory* wic = nullptr;
    HSTRING cls = nullptr;
    const wchar_t* name = L"Windows.Data.Pdf.PdfDocument";
    if (FAILED(CreateRandomAccessStreamOnFile(path.c_str(), 0 /*read*/, IID_IRandomAccessStreamX, (void**)&fileStream))) return false;
    if (SUCCEEDED(WindowsCreateString(name, (UINT32)wcslen(name), &cls)) &&
        SUCCEEDED(RoGetActivationFactory(cls, IID_IPdfDocumentStaticsX, (void**)&statics)) &&
        SUCCEEDED(statics->LoadFromStreamAsync((IInspectable*)fileStream, &loadOp)) && Wait(loadOp, 8000, cancelled) &&
        SUCCEEDED(loadOp->GetResults((void**)&docInsp)) && docInsp &&
        SUCCEEDED(docInsp->QueryInterface(IID_IPdfDocumentX, (void**)&doc)) &&
        SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        ok = true;
        UINT32 count = 0;
        doc->get_PageCount(&count);
        for (UINT32 i = 0; i < count && (int)i < maxPages && !cancelled(); i++) {
            IInspectable* pageInsp = nullptr;
            IPdfPageX* page = nullptr;
            IInspectable* memInsp = nullptr;
            IUnknown* mem = nullptr;
            IAsyncOpX* act = nullptr;
            IStream* st = nullptr;
            HSTRING memCls = nullptr;
            const wchar_t* memName = L"Windows.Storage.Streams.InMemoryRandomAccessStream";
            if (SUCCEEDED(doc->GetPage(i, &pageInsp)) && SUCCEEDED(pageInsp->QueryInterface(IID_IPdfPageX, (void**)&page)) &&
                SUCCEEDED(WindowsCreateString(memName, (UINT32)wcslen(memName), &memCls)) &&
                SUCCEEDED(RoActivateInstance(memCls, &memInsp)) &&
                SUCCEEDED(memInsp->QueryInterface(IID_IRandomAccessStreamX, (void**)&mem)) &&
                SUCCEEDED(page->RenderToStreamAsync((IInspectable*)mem, &act)) && Wait(act, 8000, cancelled) &&
                SUCCEEDED(CreateStreamOverRandomAccessStream(mem, IID_PPV_ARGS(&st)))) {
                LARGE_INTEGER zero = {};
                st->Seek(zero, STREAM_SEEK_SET, nullptr);
                IWICBitmapDecoder* dec = nullptr;
                IWICBitmapFrameDecode* fr = nullptr;
                IWICBitmapScaler* sc = nullptr;
                IWICFormatConverter* cv = nullptr;
                UINT pw = 0, ph = 0;
                if (SUCCEEDED(wic->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) &&
                    SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&pw, &ph)) && pw && ph) {
                    UINT tw = (UINT)widthPx, th = (UINT)((double)ph * widthPx / pw);
                    if (SUCCEEDED(wic->CreateBitmapScaler(&sc)) &&
                        SUCCEEDED(sc->Initialize(fr, tw, th, WICBitmapInterpolationModeFant)) &&
                        SUCCEEDED(wic->CreateFormatConverter(&cv)) &&
                        SUCCEEDED(cv->Initialize(sc, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                                 WICBitmapPaletteTypeCustom))) {
                        Page p;
                        p.index = (int)i;
                        p.count = (int)count;
                        p.w = (int)tw;
                        p.h = (int)th;
                        p.bgra.resize((size_t)tw * th * 4);
                        if (SUCCEEDED(cv->CopyPixels(nullptr, tw * 4, (UINT)p.bgra.size(), p.bgra.data()))) {
                            // Pages can be transparent; put them on white like paper.
                            for (size_t k = 0; k < p.bgra.size(); k += 4) {
                                BYTE a = p.bgra[k + 3];
                                for (int c = 0; c < 3; c++) p.bgra[k + c] = (BYTE)(p.bgra[k + c] + (255 - a));
                                p.bgra[k + 3] = 255;
                            }
                            onPage(std::move(p));
                        }
                    }
                }
                if (cv) cv->Release();
                if (sc) sc->Release();
                if (fr) fr->Release();
                if (dec) dec->Release();
            }
            if (st) st->Release();
            if (act) act->Release();
            if (mem) mem->Release();
            if (memInsp) memInsp->Release();
            if (memCls) WindowsDeleteString(memCls);
            if (page) page->Release();
            if (pageInsp) pageInsp->Release();
        }
    }
    if (wic) wic->Release();
    if (doc) doc->Release();
    if (docInsp) docInsp->Release();
    if (loadOp) loadOp->Release();
    if (statics) statics->Release();
    if (cls) WindowsDeleteString(cls);
    if (fileStream) fileStream->Release();
    return ok;
}

}  // namespace Pdf
