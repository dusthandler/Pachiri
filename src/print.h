#pragma once

// Printing a photo. Windows has its own dialog for that, «Imprimir imágenes», the one of the Explorer's right click:
// paper, quality, size of the photo on it (whole page, 10 x 15, 13 x 18...) and copies, with a preview. It wants a file:
// the photo itself, or a temporary one with what is on screen if it is turned or in a format that not every PC knows.
//
// That dialog lives in another process, which is Pachiri.exe started with --imprimir. The window with the photo stays
// free and can be closed while it prints, and the viewer does not load anything for this.

#include "image_loader.h"

#include <commdlg.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <string>
#include <vector>

namespace pachiri_print {

// ---------------------------------------------------------------------------------------------
// In the viewer
// ---------------------------------------------------------------------------------------------

inline constexpr const wchar_t* kFolder = L"Pachiri-imprimir-"; // each temporary file goes in one of these

// The photo that is on screen can go as it is: nothing to turn, no colors to convert, nothing see-through (the paper is
// white, and who knows what that dialog would put there)
inline bool PrintsAsItIs(const LoadedImage& img, int rotationSteps, bool flipH) {
    const bool known = img.container == GUID_ContainerFormatJpeg || img.container == GUID_ContainerFormatPng ||
                       img.container == GUID_ContainerFormatBmp || img.container == GUID_ContainerFormatTiff;
    return known && img.asStored && !img.hasAlpha && rotationSteps % 4 == 0 && !flipH;
}

// A JPEG with what is on screen, at full size (up to what the best paper can show), in a folder of its own
inline bool WriteCopy(IWICImagingFactory* wic, const LoadedImage& img, size_t frame, int rotationSteps, bool flipH,
                      std::wstring& file, std::wstring& error) {
    LoadedImage full;
    LoadOptions opt;
    opt.develop = img.developed;
    if (!img.raw) opt.maxW = opt.maxH = 9000; // a whole A4 at 750 dots per inch
    if (img.container == GUID_ContainerFormatGif && img.isAnimated) { opt.onlyFrame = (int)frame; opt.maxW = opt.maxH = 0; }
    if (!LoadImageFile(wic, img.path, full, opt) || full.frames.empty()) {
        error = full.error.empty() ? L"No se pudo leer la foto para imprimirla" : full.error;
        return false;
    }
    DecodedFrame& f = full.frames[0];
    for (size_t i = 0; i + 3 < f.pixels.size(); i += 4) { // on the white of the paper
        const uint8_t clear = (uint8_t)(255 - f.pixels[i + 3]);
        if (clear) for (int c = 0; c < 4; ++c) f.pixels[i + c] = (uint8_t)(f.pixels[i + c] + clear);
    }

    wchar_t temp[MAX_PATH + 1]{};
    if (!GetTempPathW(MAX_PATH, temp)) { error = L"No se pudo preparar la foto para imprimirla"; return false; }
    const std::wstring folder = std::wstring(temp) + kFolder + std::to_wstring(GetTickCount64());
    CreateDirectoryW(folder.c_str(), nullptr);
    file = folder + L"\\" + std::filesystem::path(img.path).stem().wstring() + L".jpg";

    ComPtr<IWICBitmap> all;
    ComPtr<IWICBitmapSource> src;
    HRESULT hr = wic->CreateBitmapFromMemory(f.width, f.height, GUID_WICPixelFormat32bppBGR, f.width * 4, (UINT)f.pixels.size(), f.pixels.data(), &all);
    src = all;
    const int rot = ((rotationSteps % 4) + 4) % 4;
    for (const WICBitmapTransformOptions turn : { rot == 1 ? WICBitmapTransformRotate90 : rot == 2 ? WICBitmapTransformRotate180
                                                  : rot == 3 ? WICBitmapTransformRotate270 : WICBitmapTransformRotate0,
                                                  flipH ? WICBitmapTransformFlipHorizontal : WICBitmapTransformRotate0 }) {
        if (turn == WICBitmapTransformRotate0 || FAILED(hr)) continue;
        ComPtr<IWICBitmapFlipRotator> turned;
        hr = wic->CreateBitmapFlipRotator(&turned);
        if (SUCCEEDED(hr)) hr = turned->Initialize(src.Get(), turn);
        src = turned;
    }
    ComPtr<IWICStream> out;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> page;
    ComPtr<IPropertyBag2> props;
    UINT w = 0, h = 0;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr)) hr = src->GetSize(&w, &h);
    if (SUCCEEDED(hr)) hr = wic->CreateStream(&out);
    if (SUCCEEDED(hr)) hr = out->InitializeFromFilename(file.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(out.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&page, &props);
    if (SUCCEEDED(hr) && props) {
        PROPBAG2 names[2]{};
        VARIANT values[2]{};
        names[0].pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        values[0].vt = VT_R4;
        values[0].fltVal = 0.97f;
        names[1].pstrName = const_cast<LPOLESTR>(L"JpegYCrCbSubsampling");
        values[1].vt = VT_UI1;
        values[1].bVal = WICJpegYCrCbSubsampling444;
        props->Write(2, names, values);
    }
    if (SUCCEEDED(hr)) hr = page->Initialize(props.Get());
    if (SUCCEEDED(hr)) hr = page->SetSize(w, h);
    if (SUCCEEDED(hr)) hr = page->SetPixelFormat(&format);
    if (SUCCEEDED(hr)) hr = page->WriteSource(src.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = page->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    if (SUCCEEDED(hr)) return true;
    page.Reset();
    encoder.Reset();
    out.Reset();
    DeleteFileW(file.c_str());
    RemoveDirectoryW(folder.c_str());
    error = L"No se pudo preparar la foto para imprimirla";
    return false;
}

inline constexpr const wchar_t* kPrint = L"--imprimir";
inline constexpr const wchar_t* kPrintAndDelete = L"--imprimir-y-borrar"; // the file is one of WriteCopy

// Opens the dialog with that file
inline bool OpenDialog(const std::wstring& file, bool temporary) {
    std::vector<wchar_t> exe(32768);
    const DWORD n = GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size());
    if (n == 0 || n >= exe.size()) return false;
    std::wstring cmd = L"\"" + std::wstring(exe.data(), n) + L"\" " + (temporary ? kPrintAndDelete : kPrint) + L" \"" + file + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.data(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    AllowSetForegroundWindow(pi.dwProcessId); // or it would open behind
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// ---------------------------------------------------------------------------------------------
// In the other process
// ---------------------------------------------------------------------------------------------

// For a Windows without the dialog of the photos: the plain one, and the photo as big as it fits
inline void PrintPlainly(const std::wstring& file) {
    LoadedImage img;
    {
        ComPtr<IWICImagingFactory> wic;
        LoadOptions opt;
        opt.maxW = opt.maxH = 6000;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
            !LoadImageFile(wic.Get(), file, img, opt) || img.frames.empty()) {
            MessageBoxW(nullptr, (L"No se ha podido preparar la foto para imprimirla.\n\n" + img.error).c_str(), L"Pachiri", MB_ICONWARNING);
            return;
        }
    }
    const DecodedFrame& f = img.frames[0];
    PRINTDLGW pd{};
    pd.lStructSize = sizeof(pd);
    pd.Flags = PD_RETURNDEFAULT;
    if (PrintDlgW(&pd) && pd.hDevMode) { // the paper, lying down if the photo is
        if (auto* mode = static_cast<DEVMODEW*>(GlobalLock(pd.hDevMode))) {
            mode->dmFields |= DM_ORIENTATION;
            mode->dmOrientation = f.width > f.height ? DMORIENT_LANDSCAPE : DMORIENT_PORTRAIT;
            GlobalUnlock(pd.hDevMode);
        }
    }
    pd.Flags = PD_RETURNDC | PD_USEDEVMODECOPIESANDCOLLATE | PD_NOPAGENUMS | PD_NOSELECTION;
    if (PrintDlgW(&pd) && pd.hDC) {
        const std::wstring name = std::filesystem::path(file).filename().wstring();
        DOCINFOW doc{};
        doc.cbSize = sizeof(doc);
        doc.lpszDocName = name.c_str();
        bool ok = StartDocW(pd.hDC, &doc) > 0;
        if (ok) {
            ok = StartPage(pd.hDC) > 0;
            const double pageW = GetDeviceCaps(pd.hDC, HORZRES), pageH = GetDeviceCaps(pd.hDC, VERTRES);
            const double dx = GetDeviceCaps(pd.hDC, LOGPIXELSX), dy = GetDeviceCaps(pd.hDC, LOGPIXELSY); // dots may not be square
            const double inch = (std::min)(pageW / dx / f.width, pageH / dy / f.height);
            const int w = (int)std::lround(f.width * inch * dx), h = (int)std::lround(f.height * inch * dy);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = (LONG)f.width;
            bi.bmiHeader.biHeight = -(LONG)f.height;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(pd.hDC, HALFTONE);
            SetBrushOrgEx(pd.hDC, 0, 0, nullptr);
            ok = ok && StretchDIBits(pd.hDC, (int)(pageW - w) / 2, (int)(pageH - h) / 2, w, h, 0, 0, (int)f.width, (int)f.height,
                                     f.pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY) != GDI_ERROR;
            ok = EndPage(pd.hDC) > 0 && ok;
            ok = EndDoc(pd.hDC) > 0 && ok;
        }
        if (!ok && GetLastError() != ERROR_CANCELLED) MessageBoxW(nullptr, L"La impresora no ha aceptado la foto.", L"Pachiri", MB_ICONWARNING);
        DeleteDC(pd.hDC);
    }
    if (pd.hDevMode) GlobalFree(pd.hDevMode);
    if (pd.hDevNames) GlobalFree(pd.hDevNames);
}

// Hands the file to «Imprimir imágenes», as if it had been dropped on it, which is how it is asked for
inline bool PrintWithWizard(const std::wstring& file) {
    static constexpr CLSID kPrintPhotos = { 0x60fd46de, 0xf830, 0x4894, { 0xa6, 0x28, 0x6f, 0xa8, 0x1b, 0xc0, 0x19, 0x0d } };
    ComPtr<IShellItem> item;
    ComPtr<IDataObject> data;
    ComPtr<IDropTarget> wizard;
    if (FAILED(SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(&item))) ||
        FAILED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data))) ||
        FAILED(CoCreateInstance(kPrintPhotos, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wizard)))) return false;
    const POINTL at{};
    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_LINK | DROPEFFECT_MOVE;
    if (FAILED(wizard->DragEnter(data.Get(), MK_LBUTTON, at, &effect))) return false;
    effect = DROPEFFECT_COPY | DROPEFFECT_LINK | DROPEFFECT_MOVE;
    return SUCCEEDED(wizard->Drop(data.Get(), MK_LBUTTON, at, &effect));
}

inline bool HasWindows() {
    bool any = false;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
        *reinterpret_cast<bool*>(lp) = true;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&any));
    return any;
}

// The whole life of that process
inline void Run(const std::wstring& file, bool temporary) {
    if (FAILED(OleInitialize(nullptr))) return;
    // The dialog works, and prints, in threads of its own that say they are alive through this counter: the process has
    // to last as long as they do
    LONG alive = 0;
    ComPtr<IUnknown> life;
    if (SUCCEEDED(SHCreateThreadRef(&alive, &life))) {
        SHSetThreadRef(life.Get());
        SHSetInstanceExplorer(life.Get());
    }
    if (PrintWithWizard(file)) {
        const ULONGLONG start = GetTickCount64();
        ULONGLONG quiet = 0; // since when there is nothing left
        while (quiet == 0 || GetTickCount64() - quiet < 1500) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            const bool busy = alive > 1 || HasWindows() || GetTickCount64() - start < 3000;
            if (busy) quiet = 0;
            else if (quiet == 0) quiet = GetTickCount64();
        }
    } else {
        PrintPlainly(file);
    }
    SHSetThreadRef(nullptr);
    SHSetInstanceExplorer(nullptr);
    life.Reset();
    const std::filesystem::path folder = std::filesystem::path(file).parent_path();
    if (temporary && folder.filename().wstring().rfind(kFolder, 0) == 0) {
        DeleteFileW(file.c_str());
        RemoveDirectoryW(folder.c_str());
    }
    OleUninitialize();
}

} // namespace pachiri_print
