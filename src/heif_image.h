#pragma once

// HEIC and AVIF photos without the extensions that Windows wants for them. heif\libheif.dll has the decoders of both inside
// and is loaded with the first photo that Windows cannot open. The Microsoft Store version goes without that DLL: there
// it is Windows that opens them, or Pachiri says which extension is missing (store_codecs.h).

#include "image_loader.h"
#include "../shared/pixels.h"

#include <libheif/heif.h>

namespace pachiri_heif {

#define PACHIRI_HEIF_FUNCS(X) \
    X(heif_context_alloc) X(heif_context_free) X(heif_context_get_security_limits) X(heif_context_read_from_memory_without_copy) \
    X(heif_context_get_primary_image_handle) X(heif_image_handle_release) X(heif_image_handle_get_width) X(heif_image_handle_get_height) \
    X(heif_image_handle_has_alpha_channel) X(heif_image_handle_is_premultiplied_alpha) X(heif_image_handle_get_luma_bits_per_pixel) \
    X(heif_image_handle_get_number_of_thumbnails) X(heif_image_handle_get_list_of_thumbnail_IDs) X(heif_image_handle_get_thumbnail) \
    X(heif_image_handle_get_color_profile_type) X(heif_image_handle_get_raw_color_profile_size) X(heif_image_handle_get_raw_color_profile) \
    X(heif_image_handle_get_nclx_color_profile) X(heif_nclx_color_profile_free) \
    X(heif_image_handle_get_list_of_metadata_block_IDs) X(heif_image_handle_get_metadata_size) X(heif_image_handle_get_metadata) \
    X(heif_decode_image) X(heif_image_release) X(heif_image_get_width) X(heif_image_get_height) X(heif_image_get_plane_readonly2)

struct Library {
#define X(fn) decltype(&::fn) fn = nullptr;
    PACHIRI_HEIF_FUNCS(X)
#undef X
    bool ok = false;

    static const Library& Get() {
        static const Library lib;
        return lib;
    }

private:
    Library() {
        std::vector<wchar_t> exe(32768);
        const DWORD n = GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size());
        std::wstring path(exe.data(), n < exe.size() ? n : 0);
        path = path.substr(0, path.find_last_of(L'\\') + 1) + L"heif\\libheif.dll";
        const HMODULE dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!dll) return;
#define X(fn) fn = reinterpret_cast<decltype(fn)>(reinterpret_cast<void*>(GetProcAddress(dll, #fn))); if (!fn) return;
        PACHIRI_HEIF_FUNCS(X)
#undef X
        ok = true;
    }
};

inline bool HasHeifExtension(const std::wstring& path) {
    const std::string ext = pachiri_raw::LowerExtension(path);
    return ext == ".heic" || ext == ".heif" || ext == ".avif";
}

// Some programs save an iPhone photo as .jpg without converting it
inline bool IsHeifInside(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char head[12]{};
    DWORD got = 0;
    const bool read = ReadFile(h, head, sizeof(head), &got, nullptr) && got == sizeof(head);
    CloseHandle(h);
    if (!read || memcmp(head + 4, "ftyp", 4)) return false;
    for (const char* brand : { "heic", "heix", "heim", "heis", "hevc", "hevx", "mif1", "mif2", "msf1", "avif", "avis" })
        if (!memcmp(head + 8, brand, 4)) return true;
    return false;
}

inline bool Available() { return Library::Get().ok; }

// Windows lacks something that this photo needs, and Pachiri has it
inline bool OpensItself(const std::wstring& path) {
    if (!HasHeifExtension(path)) return false;
#ifdef PACHIRI_TEST_BUILD
    if (GetEnvironmentVariableW(L"PACHIRI_SIN_WINDOWS", nullptr, 0) > 0) return Available();
#endif
    return !pachiri_codecs::Missing(path).empty() && Available();
}

struct Picture {
    int w = 0, h = 0;              // of these pixels
    int fullW = 0, fullH = 0;      // of the photo
    int bits = 8;
    bool premultiplied = false;
    RawBuffer pixels;              // BGRA
    std::vector<uint8_t> profile;  // ICC. Empty: they are sRGB
    std::vector<uint8_t> exif;     // what the camera wrote, as in a TIFF
};

// The colors said with numbers instead of with a profile (ITU-T H.273), which is how AVIF usually does it. Those of HDR
// (PQ and HLG) are left as they are: they need more than another color space
inline void ColorsToSrgb(int primaries, int transfer, uint8_t* px, int w, int h) {
    const float* m = nullptr;
    static const float kP3[9] = { 1.2249401763f, -0.2249401763f, 0, -0.0420569547f, 1.0420569547f, 0, -0.0196375546f, -0.0786360456f, 1.0982736002f };
    static const float kBt2020[9] = { 1.6604910021f, -0.5876411388f, -0.0728498633f, -0.1245504745f, 1.1328998971f, -0.0083494226f,
                                      -0.0181507634f, -0.1005788980f, 1.1187296614f };
    if (primaries == heif_color_primaries_SMPTE_EG_432_1 || primaries == heif_color_primaries_SMPTE_RP_431_2) m = kP3;
    else if (primaries == heif_color_primaries_ITU_R_BT_2020_2_and_2100_0) m = kBt2020;
    if (!m) return;
    float light[3][256], to[9];
    for (int v = 0; v < 256; ++v) {
        const float x = (float)v / 255.0f;
        float l = 0;
        switch (transfer) {
        case heif_transfer_characteristic_ITU_R_BT_709_5:
        case heif_transfer_characteristic_ITU_R_BT_601_6:
        case heif_transfer_characteristic_IEC_61966_2_1:
        case heif_transfer_characteristic_ITU_R_BT_2020_2_10bit:
        case heif_transfer_characteristic_ITU_R_BT_2020_2_12bit: l = pachiri::SrgbToLinear(x); break;
        case heif_transfer_characteristic_ITU_R_BT_470_6_System_M: l = std::pow(x, 2.2f); break;
        case heif_transfer_characteristic_ITU_R_BT_470_6_System_B_G: l = std::pow(x, 2.8f); break;
        case heif_transfer_characteristic_linear: l = x; break;
        default: return;
        }
        light[0][v] = light[1][v] = light[2][v] = l;
    }
    std::copy(m, m + 9, to);
    std::make_unique<pachiri::RgbToSrgb>(light, to)->Convert(px, w, h, true);
}

// maxW and maxH: what it is going to be seen at, 0 for all of it. Only for something as small as a thumbnail it makes a
// difference: the camera has already put one inside
inline bool Decode(const std::vector<uint8_t>& file, UINT maxW, UINT maxH, Picture& out, std::wstring& error) {
    const Library& lib = Library::Get();
    const std::wstring damaged = L"La foto está dañada o usa una variante que Pachiri no conoce";
    using Handle = std::unique_ptr<heif_image_handle, decltype(lib.heif_image_handle_release)>;

    std::unique_ptr<heif_context, decltype(lib.heif_context_free)> ctx(lib.heif_context_alloc(), lib.heif_context_free);
    if (!ctx) { error = L"No hay memoria libre suficiente para esta imagen"; return false; }
    heif_security_limits* limits = lib.heif_context_get_security_limits(ctx.get());
    limits->max_image_size_pixels = kMaxSourcePixels;
    limits->max_memory_block_size = kMaxDecodedBytes; // a photo of 200 megapixels does not fit in what it allows
    heif_image_handle* raw = nullptr;
    if (lib.heif_context_read_from_memory_without_copy(ctx.get(), file.data(), file.size(), nullptr).code != heif_error_Ok ||
        lib.heif_context_get_primary_image_handle(ctx.get(), &raw).code != heif_error_Ok || !raw) { error = damaged; return false; }
    const Handle photo(raw, lib.heif_image_handle_release);

    out.fullW = lib.heif_image_handle_get_width(photo.get());
    out.fullH = lib.heif_image_handle_get_height(photo.get());
    if (out.fullW <= 0 || out.fullH <= 0) { error = L"La imagen no tiene un tamaño válido"; return false; }
    if (!CheckDecodeBudget((UINT)out.fullW, (UINT)out.fullH, error)) return false;
    out.bits = (std::max)(8, lib.heif_image_handle_get_luma_bits_per_pixel(photo.get()));

    Handle thumb(nullptr, lib.heif_image_handle_release);
    const double s = maxW > 0 && maxH > 0 ? (std::min)({ 1.0, (double)maxW / out.fullW, (double)maxH / out.fullH }) : 1.0;
    heif_item_id id = 0;
    if (s * (std::max)(out.fullW, out.fullH) <= 512 && lib.heif_image_handle_get_number_of_thumbnails(photo.get()) > 0 &&
        lib.heif_image_handle_get_list_of_thumbnail_IDs(photo.get(), &id, 1) == 1) {
        heif_image_handle* t = nullptr;
        if (lib.heif_image_handle_get_thumbnail(photo.get(), id, &t).code == heif_error_Ok && t) {
            thumb.reset(t);
            const int w = lib.heif_image_handle_get_width(t), h = lib.heif_image_handle_get_height(t);
            const bool bigEnough = w >= out.fullW * s * 0.9 && h >= out.fullH * s * 0.9;
            const bool sameShape = w > 0 && h > 0 && std::fabs((double)w / h * out.fullH / out.fullW - 1) < 0.05; // some do not turn it
            if (!bigEnough || !sameShape) thumb.reset();
        }
    }
    const heif_image_handle* use = thumb ? thumb.get() : photo.get();

    heif_image* decoded = nullptr;
    const heif_error e = lib.heif_decode_image(use, &decoded, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, nullptr);
    if (e.code != heif_error_Ok || !decoded) { error = damaged; return false; }
    const std::unique_ptr<heif_image, decltype(lib.heif_image_release)> image(decoded, lib.heif_image_release);
    out.w = lib.heif_image_get_width(image.get(), heif_channel_interleaved);
    out.h = lib.heif_image_get_height(image.get(), heif_channel_interleaved);
    size_t stride = 0;
    const uint8_t* rows = lib.heif_image_get_plane_readonly2(image.get(), heif_channel_interleaved, &stride);
    if (!rows || out.w <= 0 || out.h <= 0) { error = damaged; return false; }
    if (!out.pixels.allocate((size_t)out.w * out.h * 4)) { error = L"No hay memoria libre suficiente para esta imagen"; return false; }
    pachiri::ParallelRows(out.h, [&](int from, int to) {
        for (int y = from; y < to; ++y) {
            const uint8_t* src = rows + (size_t)y * stride;
            uint8_t* dst = out.pixels.data() + (size_t)y * out.w * 4;
            for (int x = 0; x < out.w; ++x, src += 4, dst += 4) { dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0]; dst[3] = src[3]; }
        }
    });
    out.premultiplied = lib.heif_image_handle_has_alpha_channel(use) && lib.heif_image_handle_is_premultiplied_alpha(use);

    switch (lib.heif_image_handle_get_color_profile_type(photo.get())) {
    case heif_color_profile_type_rICC:
    case heif_color_profile_type_prof: {
        out.profile.resize(lib.heif_image_handle_get_raw_color_profile_size(photo.get()));
        if (out.profile.empty() || lib.heif_image_handle_get_raw_color_profile(photo.get(), out.profile.data()).code != heif_error_Ok) out.profile.clear();
        break;
    }
    case heif_color_profile_type_nclx: {
        heif_color_profile_nclx* n = nullptr;
        if (lib.heif_image_handle_get_nclx_color_profile(photo.get(), &n).code != heif_error_Ok || !n) break;
        ColorsToSrgb(n->color_primaries, n->transfer_characteristics, out.pixels.data(), out.w, out.h);
        lib.heif_nclx_color_profile_free(n);
        break;
    }
    default: break;
    }

    if (lib.heif_image_handle_get_list_of_metadata_block_IDs(photo.get(), "Exif", &id, 1) == 1) {
        std::vector<uint8_t> block(lib.heif_image_handle_get_metadata_size(photo.get(), id));
        // The first four bytes say how many more there are before the data
        if (block.size() > 12 && lib.heif_image_handle_get_metadata(photo.get(), id, block.data()).code == heif_error_Ok) {
            const size_t skip = 4 + (size_t)((uint32_t)block[0] << 24 | (uint32_t)block[1] << 16 | (uint32_t)block[2] << 8 | block[3]);
            if (skip + 8 < block.size()) out.exif.assign(block.begin() + (ptrdiff_t)skip, block.end());
        }
    }
    return true;
}

} // namespace pachiri_heif

inline bool LoadHeifFile(IWICImagingFactory* wic, const std::wstring& path, LoadedImage& out, const LoadOptions& opt) {
    std::vector<uint8_t> file;
    if (!ReadFileBytes(path, file)) { out.error = L"No se pudo leer el archivo"; out.unreadable = true; return false; }
    out.fileSize = file.size();
    pachiri_heif::Picture p;
    if (!pachiri_heif::Decode(file, opt.maxW, opt.maxH, p, out.error)) return false;
    file = {};

    ComPtr<IWICBitmap> whole;
    const GUID& format = p.premultiplied ? GUID_WICPixelFormat32bppPBGRA : GUID_WICPixelFormat32bppBGRA;
    if (FAILED(wic->CreateBitmapFromMemory((UINT)p.w, (UINT)p.h, format, (UINT)p.w * 4, (UINT)p.pixels.size(), p.pixels.data(), &whole))) {
        out.error = L"No hay memoria libre suficiente para esta imagen";
        return false;
    }
    p.pixels.clear();
    out.width = (UINT)p.fullW;
    out.height = (UINT)p.fullH;
    out.srcBitsPerChannel = (UINT)p.bits;
    out.ownDecoder = true;

    ComPtr<IWICBitmapSource> src = whole;
    if (opt.maxW > 0 && opt.maxH > 0) {
        const double s = (std::min)((double)opt.maxW / p.w, (double)opt.maxH / p.h);
        ComPtr<IWICBitmapScaler> scaler;
        if (s < 1.0 && SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(whole.Get(), (std::max)(1u, (UINT)std::lround(p.w * s)), (std::max)(1u, (UINT)std::lround(p.h * s)),
                                         WICBitmapInterpolationModeFant))) src = scaler;
    }
    ComPtr<IWICBitmapSource> managed = src;
    ComPtr<IWICColorContext> profile;
    if (opt.colorManage && !p.profile.empty() && SUCCEEDED(wic->CreateColorContext(&profile)) &&
        SUCCEEDED(profile->InitializeFromMemory(p.profile.data(), (UINT)p.profile.size()))) managed = ProfileToSrgb(wic, profile.Get(), src.Get());

    DecodedFrame f;
    bool ok = DecodeFrameToPBGRA(wic, managed.Get(), f, out.hasAlpha, out.error);
    if (!ok && managed.Get() != src.Get()) { // a profile that cannot be used
        out.error.clear();
        f = DecodedFrame{};
        ok = DecodeFrameToPBGRA(wic, src.Get(), f, out.hasAlpha, out.error);
    }
    if (!ok) { if (out.error.empty()) out.error = L"No se pudo decodificar la imagen"; return false; }
    out.isPreview = f.width != out.width || f.height != out.height;
    out.profile = std::move(p.profile);
    out.exif = std::move(p.exif);
    out.frames.push_back(std::move(f));
    return true;
}
