#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <wincodecsdk.h>
#include <wrl/client.h>
#include <shlwapi.h>
#include <shlobj.h>

#include "../shared/audio_files.h"
#include "../shared/raw_files.h"
#include "store_codecs.h"

#include <atomic>
#include <string>
#include <vector>
#include <memory>
#include <new>
#include <algorithm>
#include <filesystem>
#include <cstdint>
#include <cstring>
#include <cmath>

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------------------------
// Limits (protect against gigantic images and "decompression bombs": a few KB PNG that claims
// to be 60000 x 60000 px would otherwise try to allocate ~14 GB and crash the app)
// ---------------------------------------------------------------------------------------------
constexpr uint64_t kMaxSourcePixels   = 1000ULL * 1000ULL * 1000ULL;   // 1 gigapixel: refuse beyond this
constexpr uint64_t kMaxDecodedBytes   = 2ULL * 1024ULL * 1024ULL * 1024ULL; // 2 GB for one full-res frame
constexpr uint64_t kGifFramesBudget   = 512ULL * 1024ULL * 1024ULL;    // all frames of an animated GIF
constexpr UINT     kMaxGifFrames      = 5000;

// Uninitialized byte buffer: avoids zero-filling (memset) 30-100 MB right before WIC overwrites every pixel.
// allocate() never throws: it returns false when there is not enough memory.
struct RawBuffer {
    std::unique_ptr<uint8_t[]> ptr;
    size_t len = 0;

    RawBuffer() = default;
    RawBuffer(RawBuffer&& o) noexcept : ptr(std::move(o.ptr)), len(o.len) { o.len = 0; }
    RawBuffer& operator=(RawBuffer&& o) noexcept {
        if (this != &o) { ptr = std::move(o.ptr); len = o.len; o.len = 0; }
        return *this;
    }
    RawBuffer(const RawBuffer&) = delete;
    RawBuffer& operator=(const RawBuffer&) = delete;

    bool allocate(size_t n) {
        ptr.reset(new (std::nothrow) uint8_t[n ? n : 1]);
        len = ptr ? n : 0;
        return ptr != nullptr;
    }
    bool assignFrom(const uint8_t* src, size_t n) {
        if (!allocate(n)) return false;
        if (n) memcpy(ptr.get(), src, n);
        return true;
    }
    void clear() noexcept { ptr.reset(); len = 0; }
    bool empty() const noexcept { return len == 0 || !ptr; }
    size_t size() const noexcept { return len; }
    uint8_t* data() noexcept { return ptr.get(); }
    const uint8_t* data() const noexcept { return ptr.get(); }
    uint8_t& operator[](size_t i) noexcept { return ptr[i]; }
    const uint8_t& operator[](size_t i) const noexcept { return ptr[i]; }
};

struct DecodedFrame {
    UINT width = 0;
    UINT height = 0;
    UINT delayMs = 100; // For animated GIFs
    RawBuffer pixels;   // Premultiplied 32bpp PBGRA for Direct2D
};

struct LoadedImage {
    std::wstring path;
    UINT width = 0;            // full-resolution size as displayed (EXIF orientation applied)
    UINT height = 0;
    uint64_t fileSize = 0;
    std::vector<DecodedFrame> frames; // may be smaller than width x height (preview / budget-scaled GIF)
    bool isAnimated = false;
    bool hasAlpha = false;
    bool isPreview = false;    // pixels were decoded at screen size, not full resolution
    UINT srcFrameCount = 1;    // frames/pages in the file (multi-page TIFF, ICO sizes, GIF frames)
    UINT srcBitsPerChannel = 8;
    GUID container = GUID_NULL;
    bool asStored = false;     // these are the pixels of the file as they are: neither turned nor with other colors
    std::wstring error;        // human readable reason when loading fails
    bool unreadable = false;   // it failed because the file could not be read: trying again can help
    std::wstring storeProduct; // it failed because Windows needs this extension of the Microsoft Store

    // HEIC and AVIF opened by Pachiri itself, without Windows
    bool ownDecoder = false;
    std::vector<uint8_t> profile; // ICC; empty if the colors are the usual ones
    std::vector<uint8_t> exif;    // data of the shot, as in a TIFF

    // Camera RAW files
    std::shared_ptr<const pachiri_raw::Info> raw; // data of the shot; null for everything else
    UINT jpegWidth = 0, jpegHeight = 0; // the JPEG that the camera put inside, upright; 0 if there is none
    bool jpegIsFull = false;            // it has every pixel of the photo
    bool developed = false;             // these pixels come from the sensor's data, not from that JPEG
};

struct LoadOptions {
    UINT maxW = 0;             // 0 = full resolution
    UINT maxH = 0;
    bool colorManage = true;   // convert embedded ICC profiles (Display P3, Adobe RGB...) to sRGB
    int onlyFrame = -1;        // GIF: compose and keep only this frame (full resolution)
    bool develop = false;      // RAW at full size: from the sensor's data, although the JPEG inside is as big
    const std::atomic<bool>* cancel = nullptr; // stops developing it
    bool operator==(const LoadOptions& o) const {
        return maxW == o.maxW && maxH == o.maxH && colorManage == o.colorManage && onlyFrame == o.onlyFrame && develop == o.develop;
    }
};

struct ThumbnailBitmapData {
    UINT width = 0;
    UINT height = 0;
    std::vector<uint8_t> pixels; // 32bpp PBGRA
};

inline std::wstring ToLowerW(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// Without the RAW ones: see pachiri_raw::IsRaw
inline bool IsSupportedImageExtension(const std::wstring& ext) {
    static const std::vector<std::wstring> kExts = {
        L".jpg", L".jpeg", L".jfif", L".png", L".webp", L".gif",
        L".bmp", L".dib", L".tif", L".tiff", L".ico",
        L".wdp", L".hdp", L".jxr", L".heic", L".heif", L".avif"
    };
    std::wstring low = ToLowerW(ext);
    return std::find(kExts.begin(), kExts.end(), low) != kExts.end();
}

// Videos are played by the video mode (libmpv), loaded only when one of these is opened
inline bool IsVideoExtension(const std::wstring& ext) {
    static const std::vector<std::wstring> kExts = {
        L".mp4", L".m4v", L".mov", L".mkv", L".webm", L".avi", L".wmv", L".asf", L".flv", L".f4v",
        L".mpg", L".mpeg", L".m2v", L".ts", L".m2ts", L".mts", L".3gp", L".3g2", L".ogv", L".vob", L".divx"
    };
    std::wstring low = ToLowerW(ext);
    return std::find(kExts.begin(), kExts.end(), low) != kExts.end();
}

inline bool IsVideoFile(const std::wstring& path) {
    return IsVideoExtension(std::filesystem::path(path).extension().wstring());
}

// Videos and audio files: what mpv opens, not WIC
inline bool IsPlayedFile(const std::wstring& path) { return IsVideoFile(path) || pachiri_audio::IsAudio(path); }

inline bool IsPictureExtension(const std::wstring& ext) { // or video
    return IsSupportedImageExtension(ext) || IsVideoExtension(ext) || pachiri_raw::IsRaw(ext);
}

inline bool SamePathI(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

// Fast index lookup (no per-file disk access like weakly_canonical)
inline size_t FindPathIndex(const std::vector<std::wstring>& files, const std::wstring& target, bool& found) {
    found = true;
    for (size_t i = 0; i < files.size(); ++i) {
        if (SamePathI(files[i], target)) return i;
    }
    std::wstring tn = std::filesystem::path(target).filename().wstring();
    for (size_t i = 0; i < files.size(); ++i) {
        if (SamePathI(std::filesystem::path(files[i]).filename().wstring(), tn)) return i;
    }
    found = false;
    return 0;
}

// The files of a folder to go through with the arrows: photos and videos. Audio files are apart: they only come with
// another one of them, or when there is nothing else in the folder
inline std::vector<std::wstring> ListMedia(const std::wstring& fileOrFolder) {
    std::vector<std::wstring> files, audios;
    std::error_code ec;
    std::filesystem::path p(fileOrFolder);
    const bool isFolder = std::filesystem::is_directory(p, ec);
    std::filesystem::path dir = isFolder ? p : p.parent_path();
    if (dir.empty()) return files;
    const bool wantsAudio = !isFolder && pachiri_audio::IsAudio(fileOrFolder);

    std::wstring dirStr = dir.wstring();
    if (dirStr.back() != L'\\' && dirStr.back() != L'/') dirStr += L'\\';

    // FindFirstFileEx with basic info + large fetch: much faster than std::filesystem on big folders
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW((dirStr + L"*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return files;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
        // macOS leaves "._foto.jpg" companion files on USB drives: they are not images
        if (fd.cFileName[0] == L'.' && fd.cFileName[1] == L'_') continue;
        const wchar_t* ext = PathFindExtensionW(fd.cFileName);
        if (!ext || !*ext) continue;
        if (!wantsAudio && IsPictureExtension(ext)) files.push_back(dirStr + fd.cFileName);
        else if ((wantsAudio || isFolder) && pachiri_audio::IsAudio(std::wstring(ext))) audios.push_back(dirStr + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (files.empty()) files = std::move(audios);

    // Natural Explorer sort (e.g. img2 before img10)
    std::sort(files.begin(), files.end(), [](const std::wstring& a, const std::wstring& b) {
        return StrCmpLogicalW(a.c_str(), b.c_str()) < 0;
    });
    return files;
}

// ---------------------------------------------------------------------------------------------
// EXIF orientation
// ---------------------------------------------------------------------------------------------
inline UINT GetExifOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> meta;
    if (FAILED(frame->GetMetadataQueryReader(&meta)) || !meta) return 1;
    PROPVARIANT prop;
    PropVariantInit(&prop);
    UINT value = 1;
    HRESULT hr = meta->GetMetadataByName(L"/app1/ifd/{ushort=274}", &prop);
    if (FAILED(hr)) {
        PropVariantClear(&prop);
        hr = meta->GetMetadataByName(L"/ifd/{ushort=274}", &prop);
    }
    if (SUCCEEDED(hr) && prop.vt == VT_UI2 && prop.uiVal >= 1 && prop.uiVal <= 8) value = prop.uiVal;
    PropVariantClear(&prop);
    return value;
}

inline WICBitmapTransformOptions OrientationToTransform(UINT o) {
    switch (o) {
        case 2: return WICBitmapTransformFlipHorizontal;
        case 3: return WICBitmapTransformRotate180;
        case 4: return WICBitmapTransformFlipVertical;
        case 5: return (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
        case 6: return WICBitmapTransformRotate90;
        case 7: return (WICBitmapTransformOptions)(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
        case 8: return WICBitmapTransformRotate270;
        default: return WICBitmapTransformRotate0;
    }
}

inline WICBitmapTransformOptions GetExifTransform(IWICBitmapFrameDecode* frame) {
    return OrientationToTransform(GetExifOrientation(frame));
}

// Orientations form a group of 8 (rotations x mirror). Each EXIF value is the 2x2 matrix that turns the
// stored pixels into the displayed picture (x right, y down). Used to rotate JPEGs WITHOUT re-encoding.
struct OrientMat { int a, b, c, d; };
inline OrientMat OrientationMatrix(UINT o) {
    static const OrientMat t[9] = {
        { 1, 0, 0, 1 },                                  // (unused)
        { 1, 0, 0, 1 }, { -1, 0, 0, 1 }, { -1, 0, 0, -1 }, { 1, 0, 0, -1 },
        { 0, 1, 1, 0 }, { 0, -1, 1, 0 }, { 0, -1, -1, 0 }, { 0, 1, -1, 0 }
    };
    return t[(o >= 1 && o <= 8) ? o : 1];
}
inline OrientMat MulOrient(const OrientMat& x, const OrientMat& y) {
    return { x.a * y.a + x.b * y.c, x.a * y.b + x.b * y.d, x.c * y.a + x.d * y.c, x.c * y.b + x.d * y.d };
}
// New orientation after the user rotates `rotationSteps` x 90 deg clockwise and then flips horizontally
inline UINT ComposeOrientation(UINT current, int rotationSteps, bool flipH) {
    OrientMat m = OrientationMatrix(current);
    const OrientMat r90 = { 0, -1, 1, 0 };
    int r = ((rotationSteps % 4) + 4) % 4;
    for (int i = 0; i < r; ++i) m = MulOrient(r90, m);
    if (flipH) m = MulOrient(OrientMat{ -1, 0, 0, 1 }, m);
    for (UINT o = 1; o <= 8; ++o) {
        OrientMat t = OrientationMatrix(o);
        if (t.a == m.a && t.b == m.b && t.c == m.c && t.d == m.d) return o;
    }
    return 1;
}

// ---------------------------------------------------------------------------------------------
// Small file helpers
// ---------------------------------------------------------------------------------------------
inline bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out, uint64_t maxBytes = 1024ULL * 1024ULL * 1024ULL) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && (uint64_t)sz.QuadPart <= maxBytes;
    if (ok) {
        try { out.resize((size_t)sz.QuadPart); } catch (...) { ok = false; }
    }
    size_t done = 0;
    while (ok && done < out.size()) {
        DWORD chunk = (DWORD)(std::min)((size_t)(64u * 1024u * 1024u), out.size() - done);
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + done, chunk, &rd, nullptr) || rd == 0) ok = false;
        done += rd;
    }
    CloseHandle(h);
    if (!ok) out.clear();
    return ok;
}

inline bool WriteFileBytes(const std::wstring& path, const std::vector<uint8_t>& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    size_t done = 0;
    while (ok && done < data.size()) {
        DWORD chunk = (DWORD)(std::min)((size_t)(64u * 1024u * 1024u), data.size() - done);
        DWORD wr = 0;
        if (!WriteFile(h, data.data() + done, chunk, &wr, nullptr) || wr != chunk) ok = false;
        done += wr;
    }
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

// Puts `temp` in place of `target`. ReplaceFile keeps the original's creation date, attributes and
// permissions (MoveFileEx would give the photo a brand-new "fecha de creación").
inline bool ReplaceOrMove(const std::wstring& temp, const std::wstring& target) {
    // A few retries: the thumbnail / prefetch threads may be reading the original for a moment
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (attempt > 0) Sleep(120);
        if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (ReplaceFileW(target.c_str(), temp.c_str(), nullptr,
                             REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr)) {
                return true;
            }
        }
        if (MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION && err != ERROR_ACCESS_DENIED &&
            err != ERROR_UNABLE_TO_REMOVE_REPLACED && err != ERROR_UNABLE_TO_MOVE_REPLACEMENT) break;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// Minimal JPEG segment parser: finds the EXIF orientation tag so it can be changed in place
// (lossless rotation, exactly what Windows Photos does) and detects Ultra HDR / MPF data.
// ---------------------------------------------------------------------------------------------
struct JpegInfo {
    bool valid = false;
    bool hasExif = false;
    bool orientPatchable = false;  // Orientation tag present as SHORT x1 -> 2 bytes to overwrite
    size_t orientValueOffset = 0;  // absolute file offset of those 2 bytes
    bool bigEndian = false;
    UINT orientation = 1;
    bool hasMpf = false;           // multi-picture data (Ultra HDR gain map, camera previews)
    size_t insertPos = 2;          // where a new EXIF segment would go (after SOI / JFIF APP0)
};

inline JpegInfo ParseJpeg(const std::vector<uint8_t>& d) {
    JpegInfo ji;
    if (d.size() < 4 || d[0] != 0xFF || d[1] != 0xD8) return ji;
    ji.valid = true;
    size_t p = 2;
    bool first = true;
    while (p + 4 <= d.size()) {
        if (d[p] != 0xFF) break;
        uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }                                  // fill byte
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD8)) { p += 2; continue; }   // markers without payload
        if (m == 0xDA || m == 0xD9) break;                                 // start of scan / end of image
        size_t len = ((size_t)d[p + 2] << 8) | d[p + 3];
        if (len < 2 || p + 2 + len > d.size()) break;
        size_t seg = p + 4;
        size_t segLen = len - 2;

        if (first && m == 0xE0) ji.insertPos = p + 2 + len;

        if (m == 0xE1 && !ji.hasExif && segLen >= 14 && memcmp(&d[seg], "Exif\0\0", 6) == 0) {
            ji.hasExif = true;
            size_t tiff = seg + 6;
            size_t tiffLen = segLen - 6;
            bool be = d[tiff] == 'M' && d[tiff + 1] == 'M';
            bool le = d[tiff] == 'I' && d[tiff + 1] == 'I';
            auto rd16 = [&](size_t off) -> uint32_t {
                const uint8_t* q = &d[tiff + off];
                return be ? ((uint32_t)q[0] << 8 | q[1]) : ((uint32_t)q[1] << 8 | q[0]);
            };
            auto rd32 = [&](size_t off) -> uint32_t {
                const uint8_t* q = &d[tiff + off];
                return be ? ((uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3])
                          : ((uint32_t)q[3] << 24 | (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0]);
            };
            if ((be || le) && rd16(2) == 42) {
                size_t ifd = rd32(4);
                if (ifd + 2 <= tiffLen) {
                    size_t n = rd16(ifd);
                    for (size_t i = 0; i < n; ++i) {
                        size_t e = ifd + 2 + i * 12;
                        if (e + 12 > tiffLen) break;
                        if (rd16(e) == 0x0112) {
                            if (rd16(e + 2) == 3 && rd32(e + 4) == 1) {
                                ji.orientPatchable = true;
                                ji.orientValueOffset = tiff + e + 8;
                                ji.bigEndian = be;
                                UINT v = rd16(e + 8);
                                ji.orientation = (v >= 1 && v <= 8) ? v : 1;
                            }
                            break;
                        }
                    }
                }
            }
        }
        if (m == 0xE2 && segLen >= 4 && memcmp(&d[seg], "MPF\0", 4) == 0) ji.hasMpf = true;

        first = false;
        p += 2 + len;
    }
    return ji;
}

// Writes the orientation without touching the compressed image data. Returns false when that is
// impossible (EXIF block present but without an Orientation tag: it would have to be rebuilt).
inline bool WriteJpegOrientation(std::vector<uint8_t>& d, const JpegInfo& ji, UINT orient) {
    if (!ji.valid) return false;
    if (ji.orientPatchable) {
        if (ji.orientValueOffset + 2 > d.size()) return false;
        if (ji.bigEndian) { d[ji.orientValueOffset] = 0; d[ji.orientValueOffset + 1] = (uint8_t)orient; }
        else              { d[ji.orientValueOffset] = (uint8_t)orient; d[ji.orientValueOffset + 1] = 0; }
        return true;
    }
    if (ji.hasExif) return false;
    if (orient == 1) return true; // nothing to store
    // No EXIF at all (WhatsApp, screenshots...): insert a tiny EXIF segment holding only the orientation.
    // Inserting before any MPF segment keeps its relative offsets valid.
    uint8_t app1[36] = {
        0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0,
        'M', 'M', 0x00, 0x2A, 0x00, 0x00, 0x00, 0x08,
        0x00, 0x01,
        0x01, 0x12, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, (uint8_t)orient, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    if (ji.insertPos > d.size()) return false;
    d.insert(d.begin() + (ptrdiff_t)ji.insertPos, app1, app1 + sizeof(app1));
    return true;
}

// ---------------------------------------------------------------------------------------------
// Decoding helpers
// ---------------------------------------------------------------------------------------------
inline UINT GetBitsPerChannel(IWICImagingFactory* wic, IWICBitmapSource* src) {
    WICPixelFormatGUID fmt{};
    if (!wic || !src || FAILED(src->GetPixelFormat(&fmt))) return 8;
    ComPtr<IWICComponentInfo> ci;
    if (FAILED(wic->CreateComponentInfo(fmt, &ci))) return 8;
    ComPtr<IWICPixelFormatInfo> pfi;
    if (FAILED(ci.As(&pfi))) return 8;
    UINT bpp = 0, ch = 0;
    pfi->GetBitsPerPixel(&bpp);
    pfi->GetChannelCount(&ch);
    if (ch == 0 || bpp == 0) return 8;
    return (std::max)(1u, bpp / ch);
}

// ICO files hold several sizes: show the biggest one instead of whatever comes first (often 16x16)
inline UINT SelectBestFrameIndex(IWICBitmapDecoder* decoder, const GUID& container, UINT frameCount) {
    if (container != GUID_ContainerFormatIco || frameCount <= 1) return 0;
    UINT best = 0;
    uint64_t bestArea = 0;
    for (UINT i = 0; i < frameCount; ++i) {
        ComPtr<IWICBitmapFrameDecode> f;
        UINT w = 0, h = 0;
        if (SUCCEEDED(decoder->GetFrame(i, &f)) && SUCCEEDED(f->GetSize(&w, &h)) && (uint64_t)w * h > bestArea) {
            bestArea = (uint64_t)w * h;
            best = i;
        }
    }
    return best;
}

inline bool ProfileLooksLikeSrgb(const std::vector<uint8_t>& p) {
    // sRGB profiles describe themselves as "sRGB IEC61966-2.1" / "sRGB built-in"... (ASCII or UTF-16)
    static const uint8_t a[] = { 's', 'R', 'G', 'B' };
    static const uint8_t ube[] = { 0, 's', 0, 'R', 0, 'G', 0, 'B' };
    return std::search(p.begin(), p.end(), std::begin(a), std::end(a)) != p.end() ||
           std::search(p.begin(), p.end(), std::begin(ube), std::end(ube)) != p.end();
}

// The same picture in sRGB. If its profile already is that, or it cannot be used, as it was
inline ComPtr<IWICBitmapSource> ProfileToSrgb(IWICImagingFactory* wic, IWICColorContext* profile, IWICBitmapSource* src) {
    ComPtr<IWICBitmapSource> result = src;
    UINT cb = 0;
    if (FAILED(profile->GetProfileBytes(0, nullptr, &cb)) || cb == 0 || cb > 16u * 1024u * 1024u) return result;
    std::vector<uint8_t> bytes(cb);
    if (FAILED(profile->GetProfileBytes(cb, bytes.data(), &cb))) return result;
    if (ProfileLooksLikeSrgb(bytes)) return result;

    ComPtr<IWICColorContext> srgb;
    ComPtr<IWICColorTransform> xf;
    if (SUCCEEDED(wic->CreateColorContext(&srgb)) &&
        SUCCEEDED(srgb->InitializeFromExifColorSpace(1)) &&
        SUCCEEDED(wic->CreateColorTransformer(&xf)) &&
        SUCCEEDED(xf->Initialize(src, profile, srgb.Get(), GUID_WICPixelFormat32bppBGRA))) {
        result = xf;
    }
    return result;
}

// Converts photos with an embedded non-sRGB profile (Display P3 from phones, Adobe RGB from cameras)
// to sRGB so colors look like in the Windows Photos app instead of dull / oversaturated.
inline ComPtr<IWICBitmapSource> ApplyColorManagement(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame, IWICBitmapSource* src) {
    ComPtr<IWICBitmapSource> result = src;
    UINT n = 0;
    if (FAILED(frame->GetColorContexts(0, nullptr, &n)) || n == 0 || n > 16) return result;
    std::vector<ComPtr<IWICColorContext>> ctx(n);
    std::vector<IWICColorContext*> raw(n);
    for (UINT i = 0; i < n; ++i) {
        if (FAILED(wic->CreateColorContext(&ctx[i]))) return result;
        raw[i] = ctx[i].Get();
    }
    UINT got = 0;
    if (FAILED(frame->GetColorContexts(n, raw.data(), &got)) || got == 0) return result;

    for (UINT i = 0; i < got; ++i) {
        WICColorContextType type{};
        if (SUCCEEDED(raw[i]->GetType(&type)) && type == WICColorContextProfile) return ProfileToSrgb(wic, raw[i], src);
    }
    return result;
}

inline bool CheckDecodeBudget(UINT w, UINT h, std::wstring& error) {
    uint64_t bytes = (uint64_t)w * h * 4ULL;
    if (bytes > kMaxDecodedBytes) {
        error = L"Imagen demasiado grande para abrirla a tamaño completo";
        return false;
    }
    MEMORYSTATUSEX ms{ sizeof(ms) };
    if (GlobalMemoryStatusEx(&ms) && bytes > ms.ullAvailPhys / 10ULL * 8ULL) {
        error = L"No hay memoria libre suficiente para esta imagen";
        return false;
    }
    return true;
}

inline bool DecodeFrameToPBGRA(IWICImagingFactory* wic, IWICBitmapSource* source, DecodedFrame& out, bool& hasAlphaOut, std::wstring& error) {
    UINT w = 0, h = 0;
    if (FAILED(source->GetSize(&w, &h)) || w == 0 || h == 0) { error = L"La imagen no tiene un tamaño válido"; return false; }
    if (!CheckDecodeBudget(w, h, error)) return false;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return false;
    if (FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        error = L"Formato de color no compatible";
        return false;
    }

    out.width = w;
    out.height = h;
    if (!out.pixels.allocate((size_t)w * h * 4)) {
        error = L"No hay memoria libre suficiente para esta imagen";
        return false;
    }
    if (FAILED(converter->CopyPixels(nullptr, w * 4, (UINT)out.pixels.size(), out.pixels.data()))) {
        out.pixels.clear();
        error = L"El archivo está dañado o incompleto";
        return false;
    }

    // Quick alpha check (sample pixels to stay fast; only used to decide the checkerboard)
    if (!hasAlphaOut) {
        size_t totalPixels = (size_t)w * h;
        size_t step = (std::max)((size_t)1, totalPixels / 4096);
        for (size_t i = 0; i < totalPixels; i += step) {
            if (out.pixels[i * 4 + 3] < 255) {
                hasAlphaOut = true;
                break;
            }
        }
    }
    return true;
}

inline bool LoadAnimatedGif(IWICImagingFactory* wic, IWICBitmapDecoder* decoder, UINT frameCount, const LoadOptions& opt, LoadedImage& out) {
    // Composite GIF frames onto a full-canvas buffer so partial/delta frames render cleanly
    UINT canvasW = 0, canvasH = 0;
    ComPtr<IWICMetadataQueryReader> globalMeta;
    if (SUCCEEDED(decoder->GetMetadataQueryReader(&globalMeta)) && globalMeta) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(globalMeta->GetMetadataByName(L"/logscrdesc/Width", &pv)) && pv.vt == VT_UI2) canvasW = pv.uiVal;
        PropVariantClear(&pv);
        if (SUCCEEDED(globalMeta->GetMetadataByName(L"/logscrdesc/Height", &pv)) && pv.vt == VT_UI2) canvasH = pv.uiVal;
        PropVariantClear(&pv);
    }
    if (canvasW == 0 || canvasH == 0) {
        ComPtr<IWICBitmapFrameDecode> f0;
        if (SUCCEEDED(decoder->GetFrame(0, &f0))) f0->GetSize(&canvasW, &canvasH);
    }
    if (canvasW == 0 || canvasH == 0) { out.error = L"El GIF no tiene un tamaño válido"; return false; }
    if ((uint64_t)canvasW * canvasH > kMaxSourcePixels) { out.error = L"Imagen demasiado grande"; return false; }

    const size_t canvasBytes = (size_t)canvasW * canvasH * 4;
    UINT totalFrames = (std::min)(frameCount, kMaxGifFrames);
    bool single = opt.onlyFrame >= 0;
    UINT lastFrame = single ? (std::min)((UINT)opt.onlyFrame, totalFrames - 1) : totalFrames - 1;

    // Long / big GIFs: instead of cutting the animation short, keep every frame at a reduced size
    UINT outW = canvasW, outH = canvasH;
    if (!single && (uint64_t)canvasBytes * totalFrames > kGifFramesBudget) {
        double s = std::sqrt((double)kGifFramesBudget / ((double)canvasBytes * totalFrames));
        outW = (std::max)(1u, (UINT)(canvasW * s));
        outH = (std::max)(1u, (UINT)(canvasH * s));
    }
    bool scaled = (outW != canvasW || outH != canvasH);

    std::vector<uint8_t> canvas, prevCanvas;
    try {
        canvas.assign(canvasBytes, 0);
    } catch (...) {
        out.error = L"No hay memoria libre suficiente para este GIF";
        return false;
    }
    int prevDisposal = 0;
    UINT prevLeft = 0, prevTop = 0, prevW = 0, prevH = 0;
    std::wstring err;

    for (UINT i = 0; i <= lastFrame; ++i) {
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(i, &frame))) break;

        UINT fLeft = 0, fTop = 0, fW = 0, fH = 0;
        frame->GetSize(&fW, &fH);
        UINT delayMs = 100;
        int disposal = 0;

        ComPtr<IWICMetadataQueryReader> fMeta;
        if (SUCCEEDED(frame->GetMetadataQueryReader(&fMeta)) && fMeta) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(fMeta->GetMetadataByName(L"/imgdesc/Left", &pv)) && pv.vt == VT_UI2) fLeft = pv.uiVal;
            PropVariantClear(&pv);
            if (SUCCEEDED(fMeta->GetMetadataByName(L"/imgdesc/Top", &pv)) && pv.vt == VT_UI2) fTop = pv.uiVal;
            PropVariantClear(&pv);
            if (SUCCEEDED(fMeta->GetMetadataByName(L"/grctlext/Delay", &pv)) && pv.vt == VT_UI2) {
                delayMs = pv.uiVal * 10;
                if (delayMs < 20) delayMs = 100; // same rule browsers use
            }
            PropVariantClear(&pv);
            if (SUCCEEDED(fMeta->GetMetadataByName(L"/grctlext/Disposal", &pv)) && pv.vt == VT_UI1) {
                disposal = pv.bVal;
            }
            PropVariantClear(&pv);
        }

        if (i > 0) {
            if (prevDisposal == 2) {
                for (UINT y = prevTop; y < (std::min)(canvasH, prevTop + prevH); ++y) {
                    for (UINT x = prevLeft; x < (std::min)(canvasW, prevLeft + prevW); ++x) {
                        size_t idx = ((size_t)y * canvasW + x) * 4;
                        canvas[idx] = canvas[idx + 1] = canvas[idx + 2] = canvas[idx + 3] = 0;
                    }
                }
            } else if (prevDisposal == 3 && !prevCanvas.empty()) {
                canvas = prevCanvas;
            }
        }
        if (disposal == 3) {
            try { prevCanvas = canvas; } catch (...) { prevCanvas.clear(); }
        }

        DecodedFrame rawFrame;
        bool alpha = false;
        if (DecodeFrameToPBGRA(wic, frame.Get(), rawFrame, alpha, err)) {
            if (alpha) out.hasAlpha = true;
            for (UINT y = 0; y < rawFrame.height; ++y) {
                UINT cy = fTop + y;
                if (cy >= canvasH) break;
                for (UINT x = 0; x < rawFrame.width; ++x) {
                    UINT cx = fLeft + x;
                    if (cx >= canvasW) break;
                    size_t sIdx = ((size_t)y * rawFrame.width + x) * 4;
                    size_t dIdx = ((size_t)cy * canvasW + cx) * 4;
                    uint8_t sa = rawFrame.pixels[sIdx + 3];
                    if (sa == 255) {
                        canvas[dIdx + 0] = rawFrame.pixels[sIdx + 0];
                        canvas[dIdx + 1] = rawFrame.pixels[sIdx + 1];
                        canvas[dIdx + 2] = rawFrame.pixels[sIdx + 2];
                        canvas[dIdx + 3] = 255;
                    } else if (sa > 0) {
                        uint32_t invA = 255 - sa;
                        canvas[dIdx + 0] = (uint8_t)(rawFrame.pixels[sIdx + 0] + (canvas[dIdx + 0] * invA) / 255);
                        canvas[dIdx + 1] = (uint8_t)(rawFrame.pixels[sIdx + 1] + (canvas[dIdx + 1] * invA) / 255);
                        canvas[dIdx + 2] = (uint8_t)(rawFrame.pixels[sIdx + 2] + (canvas[dIdx + 2] * invA) / 255);
                        canvas[dIdx + 3] = (uint8_t)(sa + (canvas[dIdx + 3] * invA) / 255);
                    }
                }
            }
        }

        if (!single || i == lastFrame) {
            DecodedFrame composed;
            composed.width = outW;
            composed.height = outH;
            composed.delayMs = delayMs;
            bool okFrame = false;
            if (!scaled) {
                okFrame = composed.pixels.assignFrom(canvas.data(), canvas.size());
            } else if (composed.pixels.allocate((size_t)outW * outH * 4)) {
                ComPtr<IWICBitmap> cbmp;
                ComPtr<IWICBitmapScaler> sc;
                okFrame = SUCCEEDED(wic->CreateBitmapFromMemory(canvasW, canvasH, GUID_WICPixelFormat32bppPBGRA,
                              canvasW * 4, (UINT)canvas.size(), canvas.data(), &cbmp)) &&
                          SUCCEEDED(wic->CreateBitmapScaler(&sc)) &&
                          SUCCEEDED(sc->Initialize(cbmp.Get(), outW, outH, WICBitmapInterpolationModeFant)) &&
                          SUCCEEDED(sc->CopyPixels(nullptr, outW * 4, (UINT)composed.pixels.size(), composed.pixels.data()));
            }
            if (!okFrame) break; // out of memory: keep the frames we already have
            out.frames.push_back(std::move(composed));
        }

        prevDisposal = disposal;
        prevLeft = fLeft; prevTop = fTop; prevW = fW; prevH = fH;
    }
    out.width = canvasW;
    out.height = canvasH;
    out.isAnimated = !single && out.frames.size() > 1;
    if (out.frames.empty() && out.error.empty()) out.error = err.empty() ? L"No se pudo leer el GIF" : err;
    return !out.frames.empty();
}

// Everything that WIC decodes. orientation 0: the one its EXIF data says
inline bool LoadImageStream(IWICImagingFactory* wic, IStream* stream, LoadedImage& out, const LoadOptions& opt, UINT orientation = 0) {
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
        out.error = L"Formato no reconocido o archivo dañado";
        return false;
    }

    UINT frameCount = 0;
    if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) { out.error = L"El archivo no contiene ninguna imagen"; return false; }

    decoder->GetContainerFormat(&out.container);
    out.srcFrameCount = frameCount;

    if (out.container == GUID_ContainerFormatGif && frameCount > 1) {
        bool ok = LoadAnimatedGif(wic, decoder.Get(), frameCount, opt, out);
        out.srcFrameCount = frameCount;
        out.container = GUID_ContainerFormatGif;
        return ok;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(SelectBestFrameIndex(decoder.Get(), out.container, frameCount), &frame))) {
        out.error = L"El archivo está dañado";
        return false;
    }

    UINT rawW = 0, rawH = 0;
    if (FAILED(frame->GetSize(&rawW, &rawH)) || rawW == 0 || rawH == 0) { out.error = L"La imagen no tiene un tamaño válido"; return false; }
    if ((uint64_t)rawW * rawH > kMaxSourcePixels) {
        out.error = L"Imagen demasiado grande (" + std::to_wstring((uint64_t)rawW * rawH / 1000000ULL) + L" megapíxeles)";
        return false;
    }
    out.srcBitsPerChannel = GetBitsPerChannel(wic, frame.Get());

    WICBitmapTransformOptions exifOpt = orientation ? OrientationToTransform(orientation) : GetExifTransform(frame.Get());
    bool swapped = (exifOpt & WICBitmapTransformRotate90) != 0; // true for 90 and 270 deg
    out.width = swapped ? rawH : rawW;
    out.height = swapped ? rawW : rawH;

    ComPtr<IWICBitmapSource> src = frame;

    // Preview: decode at screen size. JPEG uses DCT scale-on-decode (much faster, much less RAM);
    // the full resolution is loaded later only if you zoom past what the screen can show.
    if (opt.maxW > 0 && opt.maxH > 0) {
        double s = (std::min)((double)opt.maxW / out.width, (double)opt.maxH / out.height);
        if (s < 1.0) {
            UINT sw = (std::max)(1u, (UINT)std::lround(rawW * s));
            UINT sh = (std::max)(1u, (UINT)std::lround(rawH * s));
            ComPtr<IWICBitmapScaler> scaler;
            if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame.Get(), sw, sh, WICBitmapInterpolationModeFant))) {
                src = scaler;
                out.isPreview = true;
            }
        }
    }

    if (exifOpt != WICBitmapTransformRotate0) {
        // A flip-rotator pulls its source column by column: on top of a scaler (or a big JPEG) that means
        // decoding the photo again for every column (10+ s for a phone photo). Decode once into memory first.
        ComPtr<IWICBitmap> cached;
        if (SUCCEEDED(wic->CreateBitmapFromSource(src.Get(), WICBitmapCacheOnLoad, &cached))) src = cached;
        ComPtr<IWICBitmapFlipRotator> rotator;
        if (SUCCEEDED(wic->CreateBitmapFlipRotator(&rotator)) &&
            SUCCEEDED(rotator->Initialize(src.Get(), exifOpt))) {
            src = rotator;
        }
    }

    ComPtr<IWICBitmapSource> managed = opt.colorManage ? ApplyColorManagement(wic, frame.Get(), src.Get()) : src;

    DecodedFrame df;
    bool decoded = DecodeFrameToPBGRA(wic, managed.Get(), df, out.hasAlpha, out.error);
    if (!decoded && managed.Get() != src.Get()) {
        // Some exotic ICC profiles can't be converted: show the photo without color conversion
        out.error.clear();
        df = DecodedFrame{};
        decoded = DecodeFrameToPBGRA(wic, src.Get(), df, out.hasAlpha, out.error);
    }
    if (!decoded) {
        if (out.error.empty()) out.error = L"No se pudo decodificar la imagen";
        return false;
    }
    if (!out.isPreview) { out.width = df.width; out.height = df.height; }
    out.asStored = exifOpt == WICBitmapTransformRotate0 && managed.Get() == src.Get();
    out.frames.push_back(std::move(df));
    return true;
}

// Camera RAW files: raw_image.h
inline bool LoadRawFile(IWICImagingFactory* wic, const std::wstring& path, LoadedImage& out, const LoadOptions& opt);
inline bool ThumbnailByLoading(IWICImagingFactory* wic, const std::wstring& path, UINT maxW, UINT maxH, ThumbnailBitmapData& out);
inline bool ReadRawJpeg(IWICImagingFactory* wic, const std::wstring& path, std::vector<uint8_t>& jpeg, UINT& w, UINT& h, UINT& orientation);

// HEIC and AVIF photos in a Windows without their extensions: heif_image.h
inline bool LoadHeifFile(IWICImagingFactory* wic, const std::wstring& path, LoadedImage& out, const LoadOptions& opt);
namespace pachiri_heif {
inline bool OpensItself(const std::wstring& path);
inline bool IsHeifInside(const std::wstring& path);
inline bool Available();
}

inline bool LoadImageFile(IWICImagingFactory* wic, const std::wstring& path, LoadedImage& out, const LoadOptions& opt = LoadOptions{}) {
    out = LoadedImage{};
    out.path = path;
    if (!wic) { out.error = L"No se pudo iniciar el decodificador de imágenes"; return false; }
    if (pachiri_raw::IsRaw(path)) return LoadRawFile(wic, path, out, opt);

    // Stream directly from OS page cache with full share permissions (handle closes as soon as LoadImageFile returns!)
    ComPtr<IStream> stream;
    if (FAILED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                                      FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream)) || !stream) {
        out.error = L"No se pudo leer el archivo";
        out.unreadable = true;
        return false;
    }

    STATSTG st{};
    if (SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME))) {
        if (st.cbSize.QuadPart == 0) { out.error = L"El archivo está vacío"; return false; }
        out.fileSize = st.cbSize.QuadPart;
    }
    const bool ours = pachiri_heif::OpensItself(path);
    if (!ours && LoadImageStream(wic, stream.Get(), out, opt)) return true;
    if (ours || (pachiri_heif::IsHeifInside(path) && pachiri_heif::Available())) {
        out = LoadedImage{};
        out.path = path;
        return LoadHeifFile(wic, path, out, opt);
    }
    const auto missing = pachiri_codecs::Missing(path);
    if (!missing.empty()) {
        out.error = pachiri_codecs::Explain(missing);
        out.storeProduct = missing.front()->product;
    }
    return false;
}

inline bool DecodeThumbnail(IWICImagingFactory* wic, const std::wstring& path, UINT maxW, UINT maxH, ThumbnailBitmapData& out) {
    if (pachiri_raw::IsRaw(path) || pachiri_heif::OpensItself(path)) return ThumbnailByLoading(wic, path, maxW, maxH, out);
    ComPtr<IStream> stream;
    if (FAILED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                                      FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream)) || !stream) {
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) return false;

    UINT frameCount = 0;
    GUID container{};
    decoder->GetFrameCount(&frameCount);
    decoder->GetContainerFormat(&container);

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(SelectBestFrameIndex(decoder.Get(), container, frameCount), &frame))) return false;

    UINT rawW = 0, rawH = 0;
    if (FAILED(frame->GetSize(&rawW, &rawH)) || rawW == 0 || rawH == 0) return false;
    if ((uint64_t)rawW * rawH > kMaxSourcePixels) return false;

    WICBitmapTransformOptions exifOpt = GetExifTransform(frame.Get());
    bool swapped = (exifOpt & WICBitmapTransformRotate90) != 0; // true for 90 and 270 deg
    UINT dispW = swapped ? rawH : rawW;
    UINT dispH = swapped ? rawW : rawH;

    double scale = (std::min)((double)maxW / dispW, (double)maxH / dispH);
    if (scale > 1.0) scale = 1.0;
    UINT scaledRawW = (std::max)(1u, (UINT)std::lround(rawW * scale));
    UINT scaledRawH = (std::max)(1u, (UINT)std::lround(rawH * scale));

    // Scale DIRECTLY on `frame` FIRST so WIC uses JPEG DCT scale-on-decode,
    // THEN apply EXIF orientation on the tiny scaled thumbnail.
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler))) return false;
    if (FAILED(scaler->Initialize(frame.Get(), scaledRawW, scaledRawH, WICBitmapInterpolationModeFant))) return false;

    ComPtr<IWICBitmapSource> oriented = scaler;
    if (exifOpt != WICBitmapTransformRotate0) {
        ComPtr<IWICBitmapSource> thumbSrc = scaler;
        ComPtr<IWICBitmap> cached; // decode the tiny thumbnail once, then rotate it in memory
        if (SUCCEEDED(wic->CreateBitmapFromSource(scaler.Get(), WICBitmapCacheOnLoad, &cached))) thumbSrc = cached;
        ComPtr<IWICBitmapFlipRotator> rot;
        if (SUCCEEDED(wic->CreateBitmapFlipRotator(&rot)) && SUCCEEDED(rot->Initialize(thumbSrc.Get(), exifOpt))) {
            oriented = rot;
        }
    }

    UINT tw = 0, th = 0;
    if (FAILED(oriented->GetSize(&tw, &th)) || tw == 0 || th == 0) return false;

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(oriented.Get(), GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;

    out.width = tw;
    out.height = th;
    try { out.pixels.resize((size_t)tw * th * 4); } catch (...) { return false; }
    return SUCCEEDED(conv->CopyPixels(nullptr, tw * 4, (UINT)out.pixels.size(), out.pixels.data()));
}

// ---------------------------------------------------------------------------------------------
// Saving (rotate / flip / crop)
// ---------------------------------------------------------------------------------------------
struct SaveResult {
    bool ok = false;
    bool lossless = false;          // JPEG rotated by changing only the EXIF orientation
    bool unchanged = false;         // nothing had to be written
    std::wstring savedPath;
    std::wstring errorMsg;
};

struct SaveFormat {
    GUID container = GUID_ContainerFormatPng;
    bool isJpeg = false;
    bool isTiff = false;
    bool isPng = false;
    bool onlyCopy = false;          // the file is never overwritten: WebP/HEIC/AVIF/GIF/ICO... have no (lossless) encoder
                                    // and get a PNG copy; a RAW is not to be touched and gets a JPEG one
};

inline SaveFormat SaveFormatForPath(const std::wstring& path) {
    SaveFormat f;
    std::wstring ext = ToLowerW(std::filesystem::path(path).extension().wstring());
    if (pachiri_raw::IsRaw(path)) { f.container = GUID_ContainerFormatJpeg; f.isJpeg = true; f.onlyCopy = true; }
    else if (ext == L".jpg" || ext == L".jpeg" || ext == L".jfif") { f.container = GUID_ContainerFormatJpeg; f.isJpeg = true; }
    else if (ext == L".png") { f.container = GUID_ContainerFormatPng; f.isPng = true; }
    else if (ext == L".bmp" || ext == L".dib") { f.container = GUID_ContainerFormatBmp; }
    else if (ext == L".tif" || ext == L".tiff") { f.container = GUID_ContainerFormatTiff; f.isTiff = true; }
    else { f.container = GUID_ContainerFormatPng; f.isPng = true; f.onlyCopy = true; }
    return f;
}

struct SaveAnalysis {
    SaveFormat format;
    bool lossless = false;          // JPEG orientation-only path is possible
    std::wstring lossText;          // what overwriting the original would lose (empty = nothing)
};

// Works out, BEFORE saving, whether overwriting the original would lose anything, so the UI can ask.
inline SaveAnalysis AnalyzeSave(const LoadedImage& img, bool hasCrop) {
    SaveAnalysis a;
    a.format = SaveFormatForPath(img.path);
    if (img.raw) return a; // nothing is lost: the original stays as it is
    std::wstring losses;
    if (a.format.isJpeg) {
        std::vector<uint8_t> bytes;
        JpegInfo ji;
        if (ReadFileBytes(img.path, bytes)) ji = ParseJpeg(bytes);
        a.lossless = !hasCrop && ji.valid && (ji.orientPatchable || !ji.hasExif);
        if (!a.lossless) {
            losses += L"• La foto JPEG se volverá a comprimir: pierde un poco de calidad cada vez que se guarda así.\n";
            if (ji.hasMpf) losses += L"• Se perderá la información HDR (Ultra HDR) o las imágenes extra que lleva dentro.\n";
        }
    }
    if (!a.lossless && img.srcBitsPerChannel > 8) {
        losses += L"• La imagen tiene " + std::to_wstring(img.srcBitsPerChannel) + L" bits por canal y se guardará con 8.\n";
    }
    if (!a.lossless && img.srcFrameCount > 1 && !a.format.onlyCopy && img.container != GUID_ContainerFormatGif) {
        losses += L"• El archivo tiene " + std::to_wstring(img.srcFrameCount) + L" páginas y solo se guardará la que estás viendo.\n";
    }
    while (!losses.empty() && losses.back() == L'\n') losses.pop_back();
    a.lossText = losses;
    return a;
}

inline std::filesystem::path MakeCopyPath(const std::filesystem::path& origPath, const std::wstring& targetExt, bool cropped) {
    std::wstring suffix = cropped ? L"_recorte" : L"_editado";
    std::filesystem::path dir = origPath.parent_path();
    std::wstring stem = origPath.stem().wstring();
    std::filesystem::path targetPath = dir / (stem + suffix + targetExt);
    int idx = 2;
    std::error_code ec;
    while (std::filesystem::exists(targetPath, ec)) {
        targetPath = dir / (stem + suffix + L"_" + std::to_wstring(idx++) + targetExt);
    }
    return targetPath;
}

inline UINT CountColorContexts(IWICBitmapFrameDecode* frame) {
    UINT n = 0;
    if (!frame || FAILED(frame->GetColorContexts(0, nullptr, &n))) return 0;
    return n;
}

inline void CopyColorContexts(IWICImagingFactory* wic, IWICBitmapFrameDecode* src, IWICBitmapFrameEncode* dst) {
    UINT n = CountColorContexts(src);
    if (n == 0 || n > 16) return;
    std::vector<ComPtr<IWICColorContext>> ctx(n);
    std::vector<IWICColorContext*> raw(n);
    for (UINT i = 0; i < n; ++i) {
        if (FAILED(wic->CreateColorContext(&ctx[i]))) return;
        raw[i] = ctx[i].Get();
    }
    UINT got = 0;
    if (SUCCEEDED(src->GetColorContexts(n, raw.data(), &got)) && got > 0) {
        dst->SetColorContexts(got, raw.data());
    }
}

// Puts a file that is ready in its place, through a temporary one
inline bool PutInPlace(const std::vector<uint8_t>& bytes, const std::wstring& target, SaveResult& res) {
    const std::wstring temp = target + L".pachiri_tmp";
    if (!WriteFileBytes(temp, bytes)) {
        res.errorMsg = L"No se pudo crear el archivo destino";
        return false;
    }
    if (!ReplaceOrMove(temp, target)) {
        DeleteFileW(temp.c_str());
        res.errorMsg = L"No se pudo reemplazar el archivo (¿es de solo lectura?)";
        return false;
    }
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, target.c_str(), nullptr);
    res.ok = true;
    res.savedPath = target;
    return true;
}

// Saves transformed (rotationSteps * 90 CW, then flipH) and optionally cropped image.
// cropRect is in the transformed (displayed) full-resolution pixel space. Width <= 0 = no crop.
// The pixels are always re-read from disk at full resolution (never the screen-size preview).
inline SaveResult SaveImageEdit(
    IWICImagingFactory* wic,
    const LoadedImage& img,
    size_t frameIndex,
    int rotationSteps,
    bool flipH,
    WICRect cropRect,
    bool overwriteOriginal
) {
    SaveResult res;
    if (!wic || img.path.empty()) {
        res.errorMsg = L"No hay imagen cargada";
        return res;
    }
    const bool hasCrop = cropRect.Width > 0 && cropRect.Height > 0;
    const SaveFormat fmt = SaveFormatForPath(img.path);
    const std::filesystem::path origPath(img.path);
    const std::wstring targetExt = !fmt.onlyCopy ? origPath.extension().wstring() : fmt.isJpeg ? L".jpg" : L".png";
    const bool toOriginal = overwriteOriginal && !fmt.onlyCopy;
    std::filesystem::path targetPath = toOriginal ? origPath : MakeCopyPath(origPath, targetExt, hasCrop);
    const std::wstring tempPath = targetPath.wstring() + L".pachiri_tmp";

    // ---- 1) JPEG rotate / flip WITHOUT re-encoding: only the EXIF orientation changes ----
    if (img.raw && !hasCrop && !img.developed) {
        // The JPEG that the camera put inside the RAW, which is what is on screen
        std::vector<uint8_t> jpeg;
        UINT w = 0, h = 0, orientation = 1;
        if (ReadRawJpeg(wic, img.path, jpeg, w, h, orientation)) {
            orientation = ComposeOrientation(orientation, rotationSteps, flipH);
            jpeg = pachiri_raw::WithExif(jpeg.data(), jpeg.size(), pachiri_raw::ExifBlock(*img.raw, (int)w, (int)h, (int)orientation));
            res.lossless = PutInPlace(jpeg, targetPath.wstring(), res);
            return res;
        }
    }
    if (fmt.isJpeg && !img.raw && !hasCrop) {
        std::vector<uint8_t> bytes;
        if (ReadFileBytes(img.path, bytes)) {
            JpegInfo ji = ParseJpeg(bytes);
            UINT newOrient = ComposeOrientation(ji.orientation, rotationSteps, flipH);
            if (toOriginal && newOrient == ji.orientation && (ji.orientPatchable || newOrient == 1)) {
                res.ok = true; res.unchanged = true; res.lossless = true; res.savedPath = img.path;
                return res;
            }
            if (WriteJpegOrientation(bytes, ji, newOrient)) {
                res.lossless = PutInPlace(bytes, targetPath.wstring(), res);
                return res;
            }
        }
    }

    // ---- 2) Re-encode: decode the ORIGINAL file again at full resolution, without color conversion ----
    LoadedImage full;
    LoadOptions lo;
    lo.colorManage = false;
    lo.develop = img.developed;
    if (img.container == GUID_ContainerFormatGif && img.isAnimated) lo.onlyFrame = (int)frameIndex;
    if (!LoadImageFile(wic, img.path, full, lo) || full.frames.empty()) {
        res.errorMsg = full.error.empty() ? L"No se pudo leer la imagen original" : full.error;
        return res;
    }
    const DecodedFrame& frame = full.frames[(std::min)(full.frames.size() - 1, (size_t)(lo.onlyFrame >= 0 ? 0 : frameIndex))];

    // Convert PBGRA back to straight BGRA so PNG/JPEG encoders write accurate colors without dark fringes
    RawBuffer straightBGRA;
    if (!straightBGRA.allocate(frame.pixels.size())) {
        res.errorMsg = L"No hay memoria libre suficiente para guardar";
        return res;
    }
    bool anyAlpha = false;
    size_t nPx = (size_t)frame.width * frame.height;
    for (size_t i = 0; i < nPx; ++i) {
        uint8_t b = frame.pixels[i * 4 + 0];
        uint8_t g = frame.pixels[i * 4 + 1];
        uint8_t r = frame.pixels[i * 4 + 2];
        uint8_t a = frame.pixels[i * 4 + 3];
        if (a == 0) {
            straightBGRA[i * 4 + 0] = straightBGRA[i * 4 + 1] = straightBGRA[i * 4 + 2] = straightBGRA[i * 4 + 3] = 0;
            anyAlpha = true;
        } else if (a == 255) {
            straightBGRA[i * 4 + 0] = b;
            straightBGRA[i * 4 + 1] = g;
            straightBGRA[i * 4 + 2] = r;
            straightBGRA[i * 4 + 3] = 255;
        } else {
            straightBGRA[i * 4 + 0] = (uint8_t)(std::min)(255, (b * 255 + a / 2) / a);
            straightBGRA[i * 4 + 1] = (uint8_t)(std::min)(255, (g * 255 + a / 2) / a);
            straightBGRA[i * 4 + 2] = (uint8_t)(std::min)(255, (r * 255 + a / 2) / a);
            straightBGRA[i * 4 + 3] = a;
            anyAlpha = true;
        }
    }

    ComPtr<IWICBitmap> memBmp;
    if (FAILED(wic->CreateBitmapFromMemory(frame.width, frame.height, GUID_WICPixelFormat32bppBGRA,
        frame.width * 4, (UINT)straightBGRA.size(), straightBGRA.data(), &memBmp))) {
        res.errorMsg = L"Error creando bitmap WIC";
        return res;
    }

    ComPtr<IWICBitmapSource> currentSrc = memBmp;

    // Apply visual rotation (CW), then horizontal flip: same order as the on-screen view
    int rot = ((rotationSteps % 4) + 4) % 4;
    if (rot != 0) {
        WICBitmapTransformOptions opt = WICBitmapTransformRotate0;
        if (rot == 1) opt = WICBitmapTransformRotate90;
        else if (rot == 2) opt = WICBitmapTransformRotate180;
        else if (rot == 3) opt = WICBitmapTransformRotate270;
        ComPtr<IWICBitmapFlipRotator> rotator;
        if (SUCCEEDED(wic->CreateBitmapFlipRotator(&rotator)) && SUCCEEDED(rotator->Initialize(currentSrc.Get(), opt))) {
            currentSrc = rotator;
        }
    }
    if (flipH) {
        ComPtr<IWICBitmapFlipRotator> flipper;
        if (SUCCEEDED(wic->CreateBitmapFlipRotator(&flipper)) && SUCCEEDED(flipper->Initialize(currentSrc.Get(), WICBitmapTransformFlipHorizontal))) {
            currentSrc = flipper;
        }
    }

    UINT srcW = 0, srcH = 0;
    currentSrc->GetSize(&srcW, &srcH);

    if (hasCrop) {
        cropRect.X = std::clamp(cropRect.X, 0, (INT)srcW - 1);
        cropRect.Y = std::clamp(cropRect.Y, 0, (INT)srcH - 1);
        cropRect.Width = std::clamp(cropRect.Width, 1, (INT)srcW - cropRect.X);
        cropRect.Height = std::clamp(cropRect.Height, 1, (INT)srcH - cropRect.Y);

        ComPtr<IWICBitmapClipper> clipper;
        if (FAILED(wic->CreateBitmapClipper(&clipper)) || FAILED(clipper->Initialize(currentSrc.Get(), &cropRect))) {
            res.errorMsg = L"Error aplicando recorte";
            return res;
        }
        currentSrc = clipper;
    }

    // Source frame of the original file: for metadata (EXIF, GPS, fecha...) and the color profile
    ComPtr<IWICBitmapDecoder> srcDec;
    ComPtr<IWICBitmapFrameDecode> srcFrame;
    GUID srcFmt{};
    if (!img.raw && !full.ownDecoder && SUCCEEDED(wic->CreateDecoderFromFilename(img.path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &srcDec))) {
        srcDec->GetContainerFormat(&srcFmt);
        UINT fc = 0;
        srcDec->GetFrameCount(&fc);
        srcDec->GetFrame(SelectBestFrameIndex(srcDec.Get(), srcFmt, fc), &srcFrame);
    }
    const bool sameContainer = srcFrame && !fmt.onlyCopy && srcFmt == fmt.container;
    ComPtr<IWICColorContext> ownProfile; // the one of a photo that Pachiri has opened without WIC
    if (!full.profile.empty() && (FAILED(wic->CreateColorContext(&ownProfile)) ||
                                  FAILED(ownProfile->InitializeFromMemory(full.profile.data(), (UINT)full.profile.size())))) ownProfile.Reset();
    const UINT srcColorCount = ownProfile ? 1 : CountColorContexts(srcFrame.Get());
    const bool writeAlpha = anyAlpha && !fmt.isJpeg;

    auto encode = [&](bool withMeta, bool withColor) -> HRESULT {
        HRESULT hr = S_OK;
        {
            ComPtr<IWICStream> outStream;
            if (FAILED(hr = wic->CreateStream(&outStream)) ||
                FAILED(hr = outStream->InitializeFromFilename(tempPath.c_str(), GENERIC_WRITE))) {
                return hr;
            }

            ComPtr<IWICBitmapEncoder> encoder;
            ComPtr<IWICBitmapFrameEncode> frameEncode;
            ComPtr<IPropertyBag2> props;
            if (FAILED(hr = wic->CreateEncoder(fmt.container, nullptr, &encoder)) ||
                FAILED(hr = encoder->Initialize(outStream.Get(), WICBitmapEncoderNoCache)) ||
                FAILED(hr = encoder->CreateNewFrame(&frameEncode, &props))) {
                return hr;
            }

            if (fmt.isJpeg && props) {
                PROPBAG2 option{};
                option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
                VARIANT varVal;
                VariantInit(&varVal);
                varVal.vt = VT_R4;
                varVal.fltVal = 0.95f;
                props->Write(1, &option, &varVal);
            }

            if (FAILED(hr = frameEncode->Initialize(props.Get()))) return hr;

            if (withMeta && sameContainer) {
                // Keep EXIF camera data, GPS, fecha de captura, PNG text chunks...
                ComPtr<IWICMetadataBlockReader> blockReader;
                ComPtr<IWICMetadataBlockWriter> blockWriter;
                if (SUCCEEDED(srcFrame.As(&blockReader)) && SUCCEEDED(frameEncode.As(&blockWriter))) {
                    blockWriter->InitializeFromBlockReader(blockReader.Get());
                }
                if (fmt.isJpeg || fmt.isTiff) {
                    // Pixels are already physically rotated: reset EXIF orientation so it isn't rotated twice
                    ComPtr<IWICMetadataQueryWriter> qw;
                    if (SUCCEEDED(frameEncode->GetMetadataQueryWriter(&qw))) {
                        PROPVARIANT v;
                        PropVariantInit(&v);
                        v.vt = VT_UI2;
                        v.uiVal = 1;
                        qw->SetMetadataByName(fmt.isJpeg ? L"/app1/ifd/{ushort=274}" : L"/ifd/{ushort=274}", &v);
                    }
                }
            }
            if (withColor && ownProfile) {
                IWICColorContext* one = ownProfile.Get();
                frameEncode->SetColorContexts(1, &one);
            } else if (withColor && srcFrame) CopyColorContexts(wic, srcFrame.Get(), frameEncode.Get());

            UINT outW = 0, outH = 0;
            currentSrc->GetSize(&outW, &outH);
            if (FAILED(hr = frameEncode->SetSize(outW, outH))) return hr;

            // Update embedded EXIF thumbnail on JPEG/TIFF so other viewers never show an old unrotated preview
            if (withMeta && (fmt.isJpeg || fmt.isTiff) && outW > 0 && outH > 0) {
                double ts = (std::min)(160.0 / outW, 160.0 / outH);
                if (ts < 1.0) {
                    UINT tw = (std::max)(1u, (UINT)std::lround(outW * ts));
                    UINT th = (std::max)(1u, (UINT)std::lround(outH * ts));
                    ComPtr<IWICBitmapScaler> tScaler;
                    if (SUCCEEDED(wic->CreateBitmapScaler(&tScaler)) &&
                        SUCCEEDED(tScaler->Initialize(currentSrc.Get(), tw, th, WICBitmapInterpolationModeFant))) {
                        frameEncode->SetThumbnail(tScaler.Get());
                    }
                }
            }

            // No transparency -> 24 bits (smaller files, and what the original almost certainly was)
            WICPixelFormatGUID pixFmt = writeAlpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
            if (FAILED(hr = frameEncode->SetPixelFormat(&pixFmt))) return hr;

            ComPtr<IWICBitmapSource> writeSrc = currentSrc;
            WICPixelFormatGUID curFmt{};
            currentSrc->GetPixelFormat(&curFmt);
            if (pixFmt != curFmt) {
                ComPtr<IWICFormatConverter> conv;
                if (SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(currentSrc.Get(), pixFmt,
                        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                    writeSrc = conv;
                }
            }

            if (SUCCEEDED(hr)) hr = frameEncode->WriteSource(writeSrc.Get(), nullptr);
            if (SUCCEEDED(hr)) hr = frameEncode->Commit();
            if (SUCCEEDED(hr)) hr = encoder->Commit();
        }
        return hr;
    };

    auto fileHasColorProfile = [&](const std::wstring& p) -> bool {
        ComPtr<IWICBitmapDecoder> d;
        ComPtr<IWICBitmapFrameDecode> f;
        return SUCCEEDED(wic->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) &&
               SUCCEEDED(d->GetFrame(0, &f)) && CountColorContexts(f.Get()) > 0;
    };

    // Metadata blocks first (they usually already carry the ICC profile). If the profile did not survive,
    // write it explicitly. If an exotic metadata block makes the encoder fail, save without metadata.
    HRESULT hr = encode(true, false);
    if (SUCCEEDED(hr) && srcColorCount > 0 && !fileHasColorProfile(tempPath)) {
        hr = encode(true, true);
        if (FAILED(hr)) hr = encode(true, false);
    }
    if (FAILED(hr)) hr = encode(false, srcColorCount > 0);
    if (FAILED(hr)) hr = encode(false, false);
    // Close our own handle on the original before replacing it (it was open for metadata / color profile)
    srcFrame.Reset();
    srcDec.Reset();

    if (FAILED(hr)) {
        DeleteFileW(tempPath.c_str());
        res.errorMsg = L"Error escribiendo imagen";
        return res;
    }

    if (img.raw) {
        // The data of the shot, which WIC does not know how to read from every RAW
        std::vector<uint8_t> jpeg;
        UINT w = 0, h = 0;
        currentSrc->GetSize(&w, &h);
        if (!ReadFileBytes(tempPath, jpeg)) { DeleteFileW(tempPath.c_str()); res.errorMsg = L"Error escribiendo imagen"; return res; }
        PutInPlace(pachiri_raw::WithExif(jpeg.data(), jpeg.size(), pachiri_raw::ExifBlock(*img.raw, (int)w, (int)h, 1)), targetPath.wstring(), res);
        return res;
    }

    if (!ReplaceOrMove(tempPath, targetPath.wstring())) {
        DeleteFileW(tempPath.c_str());
        res.errorMsg = L"No se pudo reemplazar el archivo (¿es de solo lectura?)";
        return res;
    }

    // Notify Windows Shell so File Explorer refreshes its folder thumbnail immediately
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, targetPath.c_str(), nullptr);

    res.ok = true;
    res.savedPath = targetPath.wstring();
    return res;
}
