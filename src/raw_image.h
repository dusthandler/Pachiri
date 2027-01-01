#pragma once

// Camera RAW files in the Windows version: joins the shared engine (shared/raw_photo.h) with WIC, which decodes the
// JPEGs that the cameras put inside.

#include "image_loader.h"
#include "../shared/raw_photo.h"

// A JPEG in memory. With a color profile it comes out in sRGB (`srgb` says so)
inline bool LoadJpegMemory(IWICImagingFactory* wic, const uint8_t* data, size_t size, LoadOptions opt, UINT orientation, LoadedImage& out, bool& srgb) {
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), (DWORD)size))) return false;
    srgb = opt.colorManage = pachiri_raw::HasColorProfile(data, size);
    return LoadImageStream(wic, stream.Get(), out, opt, orientation);
}

inline pachiri_raw::Photo::DecodeSmall RawLookDecoder(IWICImagingFactory* wic) {
    return [wic](const uint8_t* data, size_t size, int side, pachiri_raw::Look& look) {
        LoadedImage jpeg;
        LoadOptions opt;
        opt.maxW = opt.maxH = (UINT)side;
        if (!LoadJpegMemory(wic, data, size, opt, 1, jpeg, look.srgb) || jpeg.frames.empty()) return false;
        const DecodedFrame& f = jpeg.frames[0];
        look.w = (int)f.width;
        look.h = (int)f.height;
        look.bgr = true;
        look.px.assign(f.pixels.data(), f.pixels.data() + f.pixels.size());
        return true;
    };
}

// The JPEG inside the RAW, to be seen at w x h pixels
inline bool LoadRawPreview(IWICImagingFactory* wic, pachiri_raw::Photo& photo, int w, int h, LoadedImage& out) {
    pachiri_raw::Photo::Preview p;
    LoadOptions opt;
    opt.maxW = (UINT)w;
    opt.maxH = (UINT)h;
    bool srgb = false;
    if (!photo.GetPreview(w, h, p) || !LoadJpegMemory(wic, p.data, p.size, opt, (UINT)p.orientation, out, srgb) || out.frames.empty()) return false;
    DecodedFrame& f = out.frames[0];
    if (p.adobeRgb && !srgb) pachiri_raw::AdobeToSrgb(f.pixels.data(), (int)f.width, (int)f.height, true);
    return true;
}

inline bool LoadRawFile(IWICImagingFactory* wic, const std::wstring& path, LoadedImage& out, const LoadOptions& opt) {
    WIN32_FILE_ATTRIBUTE_DATA file{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &file)) { out.error = L"No se pudo leer el archivo"; return false; }
    out.fileSize = ((uint64_t)file.nFileSizeHigh << 32) | file.nFileSizeLow;

    pachiri_raw::Photo photo(RawLookDecoder(wic));
    if (!photo.Open(path)) {
        out.error = pachiri_raw::Library::Get().ok ? L"Pachiri no conoce este RAW: puede que esté dañado o que la cámara sea muy nueva"
                                                   : L"Falta la carpeta «raw» junto a Pachiri. Vuelve a descargarlo";
        return false;
    }
    const int W = photo.Width(), H = photo.Height();
    const bool fitted = opt.maxW > 0 && opt.maxH > 0;
    const double scale = fitted ? (std::min)({ 1.0, (double)opt.maxW / W, (double)opt.maxH / H }) : 1.0; // to fit in that size
    const int w = (int)std::ceil(W * scale), h = (int)std::ceil(H * scale);
    const bool thumbnail = fitted && (std::max)(w, h) <= 320; // for this even the smallest JPEG is good

    bool ok = false;
    if (fitted ? photo.HasPreview() || thumbnail : !opt.develop && photo.PreviewIsFull()) ok = LoadRawPreview(wic, photo, w, h, out);
    if (!ok) {
        out.frames.clear();
        out.error.clear();
        DecodedFrame f;
        ok = photo.Develop(scale <= 0.5, true, [&](int pw, int ph) -> uint8_t* {
            f.width = (UINT)pw;
            f.height = (UINT)ph;
            return CheckDecodeBudget(f.width, f.height, out.error) && f.pixels.allocate((size_t)pw * ph * 4) ? f.pixels.data() : nullptr;
        }, opt.cancel);
        if (ok) {
            out.developed = true;
            out.frames.push_back(std::move(f));
        } else if (!(opt.cancel && *opt.cancel)) { // damaged: the JPEG is what is left
            pachiri_raw::Photo again(RawLookDecoder(wic));
            ok = again.Open(path) && LoadRawPreview(wic, again, w, h, out);
        }
    }
    if (!ok) {
        if (out.error.empty()) out.error = L"Este RAW está dañado o usa una compresión que todavía no se puede leer";
        return false;
    }
    const DecodedFrame& f = out.frames[0];
    out.error.clear();
    out.container = GUID_NULL;
    out.raw = std::make_shared<pachiri_raw::Info>(photo.Data());
    out.jpegWidth = (UINT)photo.PreviewWidth();
    out.jpegHeight = (UINT)photo.PreviewHeight();
    out.jpegIsFull = photo.PreviewIsFull();
    // Developed whole, its own size counts: it can have a few pixels more than the JPEG
    out.width = out.developed && !fitted ? f.width : (UINT)W;
    out.height = out.developed && !fitted ? f.height : (UINT)H;
    out.isPreview = f.width != out.width || f.height != out.height;
    return true;
}

// Of what WIC does not open: the RAW files, and HEIC and AVIF photos in a Windows without their extensions
inline bool ThumbnailByLoading(IWICImagingFactory* wic, const std::wstring& path, UINT maxW, UINT maxH, ThumbnailBitmapData& out) {
    LoadedImage img;
    LoadOptions opt;
    opt.maxW = maxW;
    opt.maxH = maxH;
    if (!LoadImageFile(wic, path, img, opt) || img.frames.empty()) return false;
    DecodedFrame& f = img.frames[0];
    const double s = (std::min)({ 1.0, (double)maxW / f.width, (double)maxH / f.height }); // developed, it is much bigger
    out.width = (std::max)(1u, (UINT)std::lround(f.width * s));
    out.height = (std::max)(1u, (UINT)std::lround(f.height * s));
    try { out.pixels.resize((size_t)out.width * out.height * 4); } catch (...) { return false; }
    ComPtr<IWICBitmap> all;
    ComPtr<IWICBitmapScaler> scaler;
    return SUCCEEDED(wic->CreateBitmapFromMemory(f.width, f.height, GUID_WICPixelFormat32bppPBGRA, f.width * 4, (UINT)f.pixels.size(), f.pixels.data(), &all)) &&
           SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
           SUCCEEDED(scaler->Initialize(all.Get(), out.width, out.height, WICBitmapInterpolationModeFant)) &&
           SUCCEEDED(scaler->CopyPixels(nullptr, out.width * 4, (UINT)out.pixels.size(), out.pixels.data()));
}

// The JPEG of the camera with every pixel of the photo, and the EXIF orientation it needs. False if there is none, or if
// its colors are not the usual ones and it does not say so
inline bool ReadRawJpeg(IWICImagingFactory* wic, const std::wstring& path, std::vector<uint8_t>& jpeg, UINT& w, UINT& h, UINT& orientation) {
    pachiri_raw::Photo photo(RawLookDecoder(wic));
    pachiri_raw::Photo::Preview p;
    if (!photo.Open(path) || !photo.PreviewIsFull() || !photo.GetPreview(photo.Width(), photo.Height(), p)) return false;
    if (p.adobeRgb && !pachiri_raw::HasColorProfile(p.data, p.size)) return false;
    jpeg.assign(p.data, p.data + p.size);
    w = (UINT)p.w;
    h = (UINT)p.h;
    orientation = (UINT)p.orientation;
    return true;
}
