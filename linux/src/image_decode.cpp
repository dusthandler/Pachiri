#include "image_decode.h"
#include "../../shared/pixels.h"

#include <turbojpeg.h>
#include <png.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <gif_lib.h>
#include <tiffio.h>
#include <libheif/heif.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#include "../third_party/stb/stb_image.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <new>
#include <stdexcept>

#include <fcntl.h>
#include <unistd.h>

namespace {

const char* kImageExts[] = { ".jpg", ".jpeg", ".jfif", ".jpe", ".png", ".webp", ".gif", ".bmp", ".dib", ".tif",
                             ".tiff", ".ico", ".heic", ".heif", ".avif" };
const char* kVideoExts[] = { ".mp4", ".m4v", ".mov", ".mkv", ".webm", ".avi", ".wmv", ".asf", ".flv", ".f4v",
                             ".mpg", ".mpeg", ".m2v", ".ts", ".m2ts", ".mts", ".3gp", ".3g2", ".ogv", ".vob", ".divx" };

void Premultiply(std::vector<uint8_t>& px) {
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        unsigned a = px[i + 3];
        if (a == 255) continue;
        px[i] = (uint8_t)((px[i] * a + 127) / 255);
        px[i + 1] = (uint8_t)((px[i + 1] * a + 127) / 255);
        px[i + 2] = (uint8_t)((px[i + 2] * a + 127) / 255);
    }
}

void Unpremultiply(std::vector<uint8_t>& px) {
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        const unsigned a = px[i + 3];
        if (a == 0 || a == 255) continue;
        for (int k = 0; k < 3; ++k) px[i + k] = (uint8_t)std::min(255u, (px[i + k] * 255u + a / 2) / a);
    }
}

bool AnyAlpha(const std::vector<uint8_t>& px) {
    for (size_t i = 3; i < px.size(); i += 4) if (px[i] != 255) return true;
    return false;
}

// What the pixels of a file are, whatever its profile says
enum class Kind { Color, Gray, Cmyk };

// The colors of the file to sRGB, or left as they are, with their profile noted, if they are going to be saved again.
// `multiplied`: the pixels already are multiplied by their alpha.
void Manage(color::Profile profile, Kind kind, bool keep, std::vector<uint8_t>& px, int w, int h, DecodedImage& out, bool multiplied = false) {
    const color::Space space = color::SpaceOf(profile);
    if (space == color::Space::Unknown) return;
    const bool cmyk = !memcmp(&profile[16], "CMYK", 4), gray = !memcmp(&profile[16], "GRAY", 4);
    if (cmyk != (kind == Kind::Cmyk) || (gray && kind != Kind::Gray)) return; // a profile that belongs to another photo
    if (keep && !cmyk && !gray) { out.profile = std::move(profile); return; }
    if (space == color::Space::Srgb) { out.managed = true; return; }
    if (multiplied) Unpremultiply(px);
    out.managed = color::ToSrgb(profile, px.data(), w, h);
    if (multiplied) Premultiply(px);
}

// The profile of a JPEG, that can come in several pieces
color::Profile JpegProfile(const uint8_t* d, size_t n) {
    std::vector<std::pair<const uint8_t*, size_t>> parts;
    for (size_t p = 2; p + 4 <= n && d[p] == 0xFF;) {
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }
        if (m == 0xDA || m == 0xD9) break;
        const size_t len = ((size_t)d[p + 2] << 8) | d[p + 3];
        if (len < 2 || p + 2 + len > n) break;
        if (m == 0xE2 && len > 16 && !memcmp(d + p + 4, "ICC_PROFILE\0", 12)) {
            const size_t number = d[p + 16], count = d[p + 17];
            if (parts.size() < count) parts.resize(count);
            if (number >= 1 && number <= parts.size()) parts[number - 1] = { d + p + 18, len - 16 };
        }
        p += 2 + len;
    }
    color::Profile out;
    for (const auto& [data, size] : parts) {
        if (!data) return {};
        out.insert(out.end(), data, data + size);
    }
    return out;
}

// ---- EXIF orientation from a JPEG (APP1 "Exif" -> TIFF -> IFD0 tag 0x0112)
int JpegExifOrientation(const uint8_t* d, size_t n) {
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return 1;
    size_t p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF) return 1;
        uint8_t marker = d[p + 1];
        if (marker == 0xDA || marker == 0xD9) return 1; // start of scan: no more metadata
        size_t len = ((size_t)d[p + 2] << 8) | d[p + 3];
        if (marker == 0xE1 && len >= 16 && p + 2 + len <= n && !memcmp(d + p + 4, "Exif\0\0", 6)) {
            const uint8_t* t = d + p + 10;
            size_t tn = len - 8;
            bool le = t[0] == 'I';
            auto u16 = [&](size_t o) -> unsigned { if (o + 2 > tn) return 0; return le ? (t[o] | (t[o + 1] << 8)) : ((t[o] << 8) | t[o + 1]); };
            auto u32 = [&](size_t o) -> size_t { if (o + 4 > tn) return 0;
                return le ? (size_t)(t[o] | (t[o + 1] << 8) | (t[o + 2] << 16) | ((size_t)t[o + 3] << 24))
                          : (size_t)(((size_t)t[o] << 24) | (t[o + 1] << 16) | (t[o + 2] << 8) | t[o + 3]); };
            size_t ifd = u32(4);
            unsigned count = u16(ifd);
            for (unsigned i = 0; i < count && i < 512; ++i) {
                size_t e = ifd + 2 + i * 12;
                if (u16(e) == 0x0112) {
                    unsigned v = u16(e + 8);
                    return (v >= 1 && v <= 8) ? (int)v : 1;
                }
            }
            return 1;
        }
        p += 2 + len;
    }
    return 1;
}

// Applies an EXIF orientation (1..8) to RGBA pixels
void ApplyOrientation(std::vector<uint8_t>& px, int& w, int& h, int o) {
    if (o <= 1 || o > 8) return;
    const int W = w, H = h;
    bool swap = o >= 5;
    int nw = swap ? H : W, nh = swap ? W : H;
    std::vector<uint8_t> out((size_t)nw * nh * 4);
    const uint32_t* s = reinterpret_cast<const uint32_t*>(px.data());
    uint32_t* dst = reinterpret_cast<uint32_t*>(out.data());
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            int dx = 0, dy = 0;
            switch (o) {
            case 2: dx = W - 1 - x; dy = y; break;
            case 3: dx = W - 1 - x; dy = H - 1 - y; break;
            case 4: dx = x; dy = H - 1 - y; break;
            case 5: dx = y; dy = x; break;
            case 6: dx = H - 1 - y; dy = x; break;
            case 7: dx = H - 1 - y; dy = W - 1 - x; break;
            case 8: dx = y; dy = W - 1 - x; break;
            }
            dst[(size_t)dy * nw + dx] = s[(size_t)y * W + x];
        }
    }
    px.swap(out);
    w = nw; h = nh;
}

} // namespace

bool DecodeJpeg(const uint8_t* data, size_t size, int maxW, int maxH, int orientation, DecodedImage& out, bool keepColors) {
    tjhandle tj = tjInitDecompress();
    if (!tj) { out.error = "No se pudo iniciar el decodificador JPEG"; return false; }
    int w = 0, h = 0, subsamp = 0, cs = 0;
    if (tjDecompressHeader3(tj, data, (unsigned long)size, &w, &h, &subsamp, &cs) != 0) {
        out.error = "El archivo JPEG está dañado o incompleto";
        tjDestroy(tj);
        return false;
    }
    int orient = orientation ? orientation : JpegExifOrientation(data, size);
    bool swap = orient >= 5;
    int fullW = swap ? h : w, fullH = swap ? w : h;
    // Smallest libjpeg-turbo scale (1/8 .. 1) that still covers the requested size
    int sw = w, sh = h;
    if (maxW > 0 && maxH > 0) {
        int needW = swap ? maxH : maxW, needH = swap ? maxW : maxH;
        int nsf = 0;
        tjscalingfactor* sfs = tjGetScalingFactors(&nsf);
        for (int i = 0; i < nsf; ++i) {
            const tjscalingfactor& f = sfs[i];
            if (f.num > f.denom) continue;
            int tw = TJSCALED(w, f), th = TJSCALED(h, f);
            if (tw >= needW && th >= needH && (long long)tw * th < (long long)sw * sh) { sw = tw; sh = th; }
        }
    }
    std::vector<uint8_t> px((size_t)sw * sh * 4);
    bool cmyk = (cs == TJCS_CMYK || cs == TJCS_YCCK);
    int rc = tjDecompress2(tj, data, (unsigned long)size, px.data(), sw, 0, sh, cmyk ? TJPF_CMYK : TJPF_RGBA, 0);
    bool warnOnly = rc != 0 && tjGetErrorCode(tj) == TJERR_WARNING; // truncated files still show what is there
    tjDestroy(tj);
    if (rc != 0 && !warnOnly) { out.error = "El archivo JPEG está dañado"; return false; }

    color::Profile profile = JpegProfile(data, size);
    if (!profile.empty()) {
        Manage(std::move(profile), cmyk ? Kind::Cmyk : cs == TJCS_GRAY ? Kind::Gray : Kind::Color, keepColors, px, sw, sh, out);
    } else if (!cmyk && !keepColors && pachiri::ExifSaysAdobeRgb(data, size)) {
        pachiri::AdobeToSrgb(px.data(), sw, sh, false);
        out.managed = true;
    }
    if (cmyk && !out.managed) { // more or less: ink over ink. Adobe's store the values upside down
        for (size_t i = 0; i < px.size(); i += 4) {
            const unsigned k = px[i + 3];
            for (int c = 0; c < 3; ++c) px[i + c] = (uint8_t)(px[i + c] * k / 255);
            px[i + 3] = 255;
        }
    }
    ApplyOrientation(px, sw, sh, orient);
    out.width = sw; out.height = sh;
    out.fullWidth = fullW; out.fullHeight = fullH;
    out.scaled = (sw != fullW || sh != fullH);
    out.orientation = orient;
    out.format = "JPEG";
    out.losslessSource = false;
    out.frames.push_back({ std::move(px), 0 });
    return true;
}

namespace {

struct PngJob {
    explicit PngJob(const std::vector<uint8_t>& d) : data(d) {}
    ~PngJob() { png_destroy_read_struct(&png, &info, nullptr); }
    const std::vector<uint8_t>& data;
    size_t at = 0;
    png_structp png = nullptr;
    png_infop info = nullptr;
    int w = 0, h = 0;
    bool gray = false, alpha = false;
    std::vector<uint8_t> px;
    std::vector<png_bytep> rows;
    color::Profile profile;
};

// Apart from the rest because libpng leaves with a jump when something fails: nothing that has to be destroyed can be
// here, it is all in the job
bool ReadPng(PngJob& j) {
    if (setjmp(png_jmpbuf(j.png))) return false;
    png_set_read_fn(j.png, &j, [](png_structp p, png_bytep to, size_t n) {
        PngJob& job = *static_cast<PngJob*>(png_get_io_ptr(p));
        if (n > job.data.size() - job.at) png_error(p, "cut");
        memcpy(to, job.data.data() + job.at, n);
        job.at += n;
    });
    png_set_benign_errors(j.png, 1);
    png_set_option(j.png, PNG_SKIP_sRGB_CHECK_PROFILE, PNG_OPTION_ON);
    png_read_info(j.png, j.info);
    j.w = (int)png_get_image_width(j.png, j.info);
    j.h = (int)png_get_image_height(j.png, j.info);
    if ((uint64_t)j.w * j.h > 400000000ull) return false;
    const int type = png_get_color_type(j.png, j.info);
    j.gray = !(type & PNG_COLOR_MASK_COLOR);
    j.alpha = (type & PNG_COLOR_MASK_ALPHA) || png_get_valid(j.png, j.info, PNG_INFO_tRNS);

    // What its colors are, in order of preference: a profile, "sRGB", or a gamma with or without the primary colors
    char* name = nullptr;
    int method = 0;
    png_bytep icc = nullptr;
    png_uint_32 iccSize = 0;
    double gamma = 0;
    color::Chromaticities c{};
    double* xy = c.xy;
    if (png_get_iCCP(j.png, j.info, &name, &method, &icc, &iccSize)) j.profile.assign(icc, icc + iccSize);
    else if (!png_get_valid(j.png, j.info, PNG_INFO_sRGB) && png_get_gAMA(j.png, j.info, &gamma) && gamma > 0) {
        const bool primaries = png_get_cHRM(j.png, j.info, xy, xy + 1, xy + 2, xy + 3, xy + 4, xy + 5, xy + 6, xy + 7) != 0;
        j.profile = color::FromGamma(1 / gamma, primaries ? &c : nullptr);
    }

    png_set_expand(j.png); // palettes, less than 8 bits and a transparent color
    png_set_scale_16(j.png);
    if (j.gray) png_set_gray_to_rgb(j.png);
    if (!j.alpha) png_set_add_alpha(j.png, 0xFF, PNG_FILLER_AFTER);
    png_set_interlace_handling(j.png);
    png_read_update_info(j.png, j.info);
    if (png_get_rowbytes(j.png, j.info) != (size_t)j.w * 4) return false;
    j.px.resize((size_t)j.w * j.h * 4);
    j.rows.resize((size_t)j.h);
    for (int y = 0; y < j.h; ++y) j.rows[(size_t)y] = &j.px[(size_t)y * j.w * 4];
    png_read_image(j.png, j.rows.data());
    return true;
}

bool DecodePng(const std::vector<uint8_t>& data, bool keepColors, DecodedImage& out) {
    PngJob j(data);
    j.png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, [](png_structp p, png_const_charp) { png_longjmp(p, 1); },
                                   [](png_structp, png_const_charp) {});
    j.info = j.png ? png_create_info_struct(j.png) : nullptr;
    if (!j.info || !ReadPng(j)) { out.error = "El archivo PNG está dañado"; return false; }
    Manage(std::move(j.profile), j.gray ? Kind::Gray : Kind::Color, keepColors, j.px, j.w, j.h, out);
    out.width = out.fullWidth = j.w;
    out.height = out.fullHeight = j.h;
    out.hasAlpha = j.alpha && AnyAlpha(j.px);
    out.straight = keepColors;
    if (out.hasAlpha && !out.straight) Premultiply(j.px);
    out.format = "PNG";
    out.frames.push_back({ std::move(j.px), 0 });
    return true;
}

bool DecodeWebp(const std::vector<uint8_t>& data, bool firstOnly, bool keepColors, DecodedImage& out) {
    WebPBitstreamFeatures feat{};
    if (WebPGetFeatures(data.data(), data.size(), &feat) != VP8_STATUS_OK) {
        out.error = "El archivo WebP está dañado";
        return false;
    }
    WebPData wd{ data.data(), data.size() };
    color::Profile profile;
    if (data.size() > 30 && !memcmp(data.data() + 12, "VP8X", 4) && (data[20] & ICCP_FLAG)) {
        WebPDemuxer* dmx = WebPDemux(&wd);
        WebPChunkIterator it{};
        if (dmx && WebPDemuxGetChunk(dmx, "ICCP", 1, &it)) profile.assign(it.chunk.bytes, it.chunk.bytes + it.chunk.size);
        WebPDemuxReleaseChunkIterator(&it);
        WebPDemuxDelete(dmx);
    }
    const bool convert = !keepColors && color::SpaceOf(profile) == color::Space::Rgb;
    WebPAnimDecoderOptions opt;
    WebPAnimDecoderOptionsInit(&opt);
    out.straight = keepColors;
    opt.color_mode = convert || out.straight ? MODE_RGBA : MODE_rgbA; // the second one, multiplied by its alpha
    opt.use_threads = 1;
    WebPAnimDecoder* dec = WebPAnimDecoderNew(&wd, &opt);
    if (!dec) { out.error = "El archivo WebP está dañado"; return false; }
    WebPAnimInfo info{};
    WebPAnimDecoderGetInfo(dec, &info);
    int prevTs = 0;
    while (WebPAnimDecoderHasMoreFrames(dec)) {
        uint8_t* buf = nullptr;
        int ts = 0;
        if (!WebPAnimDecoderGetNext(dec, &buf, &ts)) break;
        ImageFrame f;
        f.rgba.assign(buf, buf + (size_t)info.canvas_width * info.canvas_height * 4);
        f.delayMs = std::max(20, ts - prevTs);
        prevTs = ts;
        if (!profile.empty()) Manage(profile, Kind::Color, keepColors, f.rgba, (int)info.canvas_width, (int)info.canvas_height, out);
        if (convert && feat.has_alpha) Premultiply(f.rgba);
        out.frames.push_back(std::move(f));
        if (firstOnly) break;
    }
    WebPAnimDecoderDelete(dec);
    if (out.frames.empty()) { out.error = "El archivo WebP está dañado"; return false; }
    out.width = out.fullWidth = (int)info.canvas_width;
    out.height = out.fullHeight = (int)info.canvas_height;
    out.animated = out.frames.size() > 1;
    out.hasAlpha = feat.has_alpha != 0;
    out.losslessSource = feat.format == 2;
    out.format = "WebP";
    return true;
}

bool DecodeGif(const std::string& path, bool firstOnly, DecodedImage& out) {
    int err = 0;
    GifFileType* gif = DGifOpenFileName(path.c_str(), &err);
    if (!gif) { out.error = "No se pudo abrir el GIF"; return false; }
    if (DGifSlurp(gif) != GIF_OK && gif->ImageCount == 0) {
        DGifCloseFile(gif, &err);
        out.error = "El archivo GIF está dañado";
        return false;
    }
    const int W = std::max(1, gif->SWidth), H = std::max(1, gif->SHeight);
    std::vector<uint8_t> canvas((size_t)W * H * 4, 0), saved;
    const int maxFrames = 2000;
    for (int i = 0; i < gif->ImageCount && i < maxFrames; ++i) {
        SavedImage& si = gif->SavedImages[i];
        GraphicsControlBlock gcb{};
        gcb.TransparentColor = NO_TRANSPARENT_COLOR;
        DGifSavedExtensionToGCB(gif, i, &gcb);
        ColorMapObject* cmap = si.ImageDesc.ColorMap ? si.ImageDesc.ColorMap : gif->SColorMap;
        if (gcb.DisposalMode == DISPOSE_PREVIOUS) saved = canvas;
        const GifImageDesc& d = si.ImageDesc;
        if (cmap && si.RasterBits) {
            for (int y = 0; y < d.Height; ++y) {
                int cy = d.Top + y;
                if (cy < 0 || cy >= H) continue;
                for (int x = 0; x < d.Width; ++x) {
                    int cx = d.Left + x;
                    if (cx < 0 || cx >= W) continue;
                    int idx = si.RasterBits[(size_t)y * d.Width + x];
                    if (idx == gcb.TransparentColor || idx >= cmap->ColorCount) continue;
                    const GifColorType& c = cmap->Colors[idx];
                    uint8_t* p = &canvas[((size_t)cy * W + cx) * 4];
                    p[0] = c.Red; p[1] = c.Green; p[2] = c.Blue; p[3] = 255;
                }
            }
        }
        ImageFrame f;
        f.rgba = canvas;
        f.delayMs = gcb.DelayTime <= 1 ? 100 : gcb.DelayTime * 10; // as browsers do
        out.frames.push_back(std::move(f));
        if (firstOnly) break;
        if (gcb.DisposalMode == DISPOSE_BACKGROUND) {
            for (int y = std::max(0, d.Top); y < std::min(H, d.Top + d.Height); ++y)
                memset(&canvas[((size_t)y * W + std::max(0, d.Left)) * 4], 0,
                       (size_t)std::max(0, std::min(W, d.Left + d.Width) - std::max(0, d.Left)) * 4);
        } else if (gcb.DisposalMode == DISPOSE_PREVIOUS && !saved.empty()) {
            canvas = saved;
        }
    }
    DGifCloseFile(gif, &err);
    if (out.frames.empty()) { out.error = "El GIF no contiene ninguna imagen"; return false; }
    bool alpha = false;
    for (auto& f : out.frames) { if (AnyAlpha(f.rgba)) { alpha = true; } }
    if (alpha) for (auto& f : out.frames) Premultiply(f.rgba);
    out.width = out.fullWidth = W;
    out.height = out.fullHeight = H;
    out.animated = out.frames.size() > 1;
    out.hasAlpha = alpha;
    out.format = "GIF";
    return true;
}

bool DecodeTiff(const std::string& path, bool keepColors, DecodedImage& out) {
    TIFFSetWarningHandler(nullptr);
    TIFFSetErrorHandler(nullptr);
    TIFF* tif = TIFFOpen(path.c_str(), "r");
    if (!tif) { out.error = "No se pudo abrir el TIFF"; return false; }
    out.pageCount = std::max(1, (int)TIFFNumberOfDirectories(tif));
    uint32_t w = 0, h = 0;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
    if (w == 0 || h == 0 || (uint64_t)w * h > 400000000ull) {
        TIFFClose(tif);
        out.error = "El TIFF tiene un tamaño no válido";
        return false;
    }
    std::vector<uint8_t> px((size_t)w * h * 4);
    // RGBA interface: any bit depth / color model, alpha already premultiplied, orientation applied
    int ok = TIFFReadRGBAImageOriented(tif, w, h, reinterpret_cast<uint32_t*>(px.data()), ORIENTATION_TOPLEFT, 0);
    uint16_t extra = 0;
    uint16_t* extraTypes = nullptr;
    TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extra, &extraTypes);
    if (ok && extra > 0 && extraTypes && extraTypes[0] == EXTRASAMPLE_UNSPECIFIED) {
        // Not said what it is: the transparency, or something else (Photoshop keeps the selections like this). If there is
        // more color than what it lets through, it is something else
        bool transparency = true;
        for (size_t i = 0; i < px.size() && transparency; i += 4) transparency = std::max({ px[i], px[i + 1], px[i + 2] }) <= px[i + 3];
        if (!transparency) for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    }
    uint16_t photometric = PHOTOMETRIC_RGB;
    uint32_t iccSize = 0;
    void* icc = nullptr;
    color::Profile profile;
    TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric);
    const bool gray = photometric == PHOTOMETRIC_MINISBLACK || photometric == PHOTOMETRIC_MINISWHITE;
    // CMYK, Lab... have already been converted, more or less, by libtiff
    if ((gray || photometric == PHOTOMETRIC_RGB || photometric == PHOTOMETRIC_PALETTE || photometric == PHOTOMETRIC_YCBCR) &&
        TIFFGetField(tif, TIFFTAG_ICCPROFILE, &iccSize, &icc) && icc)
        profile.assign(static_cast<const uint8_t*>(icc), static_cast<const uint8_t*>(icc) + iccSize);
    TIFFClose(tif);
    if (!ok) { out.error = "Este TIFF usa un formato que no se puede leer"; return false; }
    out.width = out.fullWidth = (int)w;
    out.height = out.fullHeight = (int)h;
    out.hasAlpha = extra > 0 && AnyAlpha(px);
    Manage(std::move(profile), gray ? Kind::Gray : Kind::Color, keepColors, px, (int)w, (int)h, out, out.hasAlpha);
    out.format = "TIFF";
    out.frames.push_back({ std::move(px), 0 });
    return true;
}

color::Profile HeifProfile(const heif_image_handle* h) {
    switch (heif_image_handle_get_color_profile_type(h)) {
    case heif_color_profile_type_rICC:
    case heif_color_profile_type_prof: {
        color::Profile p(heif_image_handle_get_raw_color_profile_size(h));
        if (p.empty() || heif_image_handle_get_raw_color_profile(h, p.data()).code != heif_error_Ok) return {};
        return p;
    }
    case heif_color_profile_type_nclx: {
        heif_color_profile_nclx* n = nullptr;
        if (heif_image_handle_get_nclx_color_profile(h, &n).code != heif_error_Ok || !n) return {};
        color::Profile p = color::FromCicp(n->color_primaries, n->transfer_characteristics);
        heif_nclx_color_profile_free(n);
        return p;
    }
    default: return {};
    }
}

bool DecodeHeif(const std::string& path, int maxW, int maxH, bool keepColors, DecodedImage& out) {
    std::string ext = LowerExt(path);
    out.format = (ext == ".avif") ? "AVIF" : "HEIC";
    heif_context* ctx = heif_context_alloc();
    heif_error e = heif_context_read_from_file(ctx, path.c_str(), nullptr);
    if (e.code != heif_error_Ok) {
        heif_context_free(ctx);
        out.error = "No se pudo leer el archivo " + out.format;
        return false;
    }
    heif_image_handle* handle = nullptr;
    heif_context_get_primary_image_handle(ctx, &handle);
    if (!handle) { heif_context_free(ctx); out.error = "El archivo no contiene ninguna imagen"; return false; }
    int fullW = heif_image_handle_get_width(handle), fullH = heif_image_handle_get_height(handle);
    // Small requests (thumbnails) use the embedded thumbnail when it is big enough
    heif_image_handle* use = handle;
    heif_image_handle* thumb = nullptr;
    if (maxW > 0 && maxH > 0 && maxW <= 512 && heif_image_handle_get_number_of_thumbnails(handle) > 0) {
        heif_item_id tid;
        heif_image_handle_get_list_of_thumbnail_IDs(handle, &tid, 1);
        if (heif_image_handle_get_thumbnail(handle, tid, &thumb).code == heif_error_Ok && thumb &&
            heif_image_handle_get_width(thumb) >= std::min(maxW, fullW) / 2) use = thumb;
    }
    bool alpha = heif_image_handle_has_alpha_channel(use) != 0;
    heif_image* img = nullptr;
    e = heif_decode_image(use, &img, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, nullptr);
    if (e.code != heif_error_Ok || !img) {
        if (thumb) heif_image_handle_release(thumb);
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        out.error = "No hay decodificador para este " + out.format;
        return false;
    }
    int w = heif_image_get_width(img, heif_channel_interleaved);
    int h = heif_image_get_height(img, heif_channel_interleaved);
    int stride = 0;
    const uint8_t* p = heif_image_get_plane_readonly(img, heif_channel_interleaved, &stride);
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) memcpy(&px[(size_t)y * w * 4], p + (size_t)y * stride, (size_t)w * 4);
    heif_image_release(img);
    color::Profile profile = HeifProfile(handle);
    if (thumb) heif_image_handle_release(thumb);
    heif_image_handle_release(handle);
    heif_context_free(ctx);
    Manage(std::move(profile), Kind::Color, keepColors, px, w, h, out);
    out.width = w; out.height = h;
    out.fullWidth = fullW; out.fullHeight = fullH;
    out.scaled = (w != fullW || h != fullH);
    out.hasAlpha = alpha && AnyAlpha(px);
    out.straight = keepColors;
    if (out.hasAlpha && !out.straight) Premultiply(px);
    out.losslessSource = false;
    out.frames.push_back({ std::move(px), 0 });
    return true;
}

bool DecodeBmpBytes(const uint8_t* d, size_t n, DecodedImage& out) {
    int w = 0, h = 0, comp = 0;
    stbi_uc* p = stbi_load_from_memory(d, (int)n, &w, &h, &comp, 4);
    if (!p) return false;
    std::vector<uint8_t> px(p, p + (size_t)w * h * 4);
    stbi_image_free(p);
    out.width = out.fullWidth = w;
    out.height = out.fullHeight = h;
    out.hasAlpha = comp == 4 && AnyAlpha(px);
    if (out.hasAlpha) Premultiply(px);
    out.frames.push_back({ std::move(px), 0 });
    return true;
}

// ICO: picks the biggest image (PNG or DIB entry)
bool DecodeIco(const std::vector<uint8_t>& d, DecodedImage& out) {
    out.format = "ICO";
    if (d.size() < 6 || d[0] != 0 || d[1] != 0 || d[2] != 1) { out.error = "El archivo ICO está dañado"; return false; }
    int count = d[4] | (d[5] << 8);
    out.pageCount = std::max(1, count);
    int best = -1;
    long bestScore = -1;
    for (int i = 0; i < count; ++i) {
        size_t e = 6 + (size_t)i * 16;
        if (e + 16 > d.size()) break;
        int w = d[e] ? d[e] : 256, h = d[e + 1] ? d[e + 1] : 256;
        int bpp = d[e + 6] | (d[e + 7] << 8);
        long score = (long)w * h * 64 + bpp;
        if (score > bestScore) { bestScore = score; best = i; }
    }
    if (best < 0) { out.error = "El archivo ICO no contiene imágenes"; return false; }
    size_t e = 6 + (size_t)best * 16;
    uint32_t size = d[e + 8] | (d[e + 9] << 8) | (d[e + 10] << 16) | ((uint32_t)d[e + 11] << 24);
    uint32_t off = d[e + 12] | (d[e + 13] << 8) | (d[e + 14] << 16) | ((uint32_t)d[e + 15] << 24);
    if ((size_t)off + size > d.size() || size < 40) { out.error = "El archivo ICO está dañado"; return false; }
    const uint8_t* img = d.data() + off;
    if (size >= 8 && !memcmp(img, "\x89PNG", 4)) {
        std::vector<uint8_t> png(img, img + size);
        bool ok = DecodePng(png, false, out);
        out.format = "ICO";
        return ok;
    }
    // DIB without file header: height covers XOR + AND masks
    int32_t bw = (int32_t)(img[4] | (img[5] << 8) | (img[6] << 16) | ((uint32_t)img[7] << 24));
    int32_t bh = (int32_t)(img[8] | (img[9] << 8) | (img[10] << 16) | ((uint32_t)img[11] << 24)) / 2;
    int bpp = img[14] | (img[15] << 8);
    uint32_t hdrSize = img[0] | (img[1] << 8) | (img[2] << 16) | ((uint32_t)img[3] << 24);
    uint32_t colors = (bpp <= 8) ? (1u << bpp) : 0;
    uint32_t pixOff = 14 + hdrSize + colors * 4;
    std::vector<uint8_t> bmp(14 + size);
    bmp[0] = 'B'; bmp[1] = 'M';
    uint32_t fsz = (uint32_t)bmp.size();
    memcpy(&bmp[2], &fsz, 4);
    memcpy(&bmp[10], &pixOff, 4);
    memcpy(&bmp[14], img, size);
    memcpy(&bmp[14 + 8], &bh, 4); // only the XOR (color) part
    DecodedImage tmp;
    if (!DecodeBmpBytes(bmp.data(), bmp.size(), tmp)) { out.error = "El archivo ICO está dañado"; return false; }
    std::vector<uint8_t>& px = tmp.frames[0].rgba;
    if (bpp < 32 && bw > 0 && bh > 0) {
        // Apply the AND mask (1 bit per pixel, rows bottom-up, padded to 32 bits)
        size_t maskOff = (pixOff - 14) + (size_t)((bw * bpp + 31) / 32) * 4 * bh;
        size_t rowBytes = (size_t)((bw + 31) / 32) * 4;
        for (int y = 0; y < bh; ++y) {
            size_t ro = maskOff + (size_t)(bh - 1 - y) * rowBytes;
            for (int x = 0; x < bw; ++x) {
                size_t bi = ro + x / 8;
                if (bi >= size) break;
                if (img[bi] & (0x80 >> (x % 8))) { uint8_t* p = &px[((size_t)y * bw + x) * 4]; p[0] = p[1] = p[2] = p[3] = 0; }
            }
        }
        tmp.hasAlpha = true;
    }
    out.width = out.fullWidth = tmp.width;
    out.height = out.fullHeight = tmp.height;
    out.hasAlpha = tmp.hasAlpha;
    out.frames = std::move(tmp.frames);
    return true;
}

} // namespace

std::string LowerExt(const std::string& path) {
    size_t dot = path.find_last_of('.');
    size_t slash = path.find_last_of('/');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    std::string e = path.substr(dot);
    for (auto& c : e) c = (char)tolower((unsigned char)c);
    return e;
}

bool IsImageExtension(const std::string& ext) {
    for (auto* e : kImageExts) if (ext == e) return true;
    return false;
}

bool IsVideoExtension(const std::string& ext) {
    for (auto* e : kVideoExts) if (ext == e) return true;
    return false;
}

bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    std::streamoff n = f.tellg();
    if (n < 0) return false;
    f.seekg(0);
    out.resize((size_t)n);
    if (n > 0) f.read(reinterpret_cast<char*>(out.data()), n);
    return (bool)f || f.eof();
}

namespace {

DecodedImage Decode(const std::string& path, int maxW, int maxH, bool firstFrameOnly, bool develop, const std::atomic<bool>* cancel, bool keepColors) {
    DecodedImage out;
    std::string ext = LowerExt(path);
    if (pachiri_raw::IsRaw(path)) { DecodeRaw(path, maxW, maxH, develop, cancel, out); return out; }
    if (ext == ".heic" || ext == ".heif" || ext == ".avif") { DecodeHeif(path, maxW, maxH, keepColors, out); return out; }
    if (ext == ".tif" || ext == ".tiff") { DecodeTiff(path, keepColors, out); return out; }
    if (ext == ".gif") { DecodeGif(path, firstFrameOnly, out); return out; }

    std::vector<uint8_t> data;
    if (!ReadFileBytes(path, data)) { out.error = "No se pudo leer el archivo"; return out; }
    if (data.empty()) { out.error = "El archivo está vacío"; return out; }
    // Trust the content over the extension (a .jpg that is really a PNG still opens)
    if (data.size() > 3 && data[0] == 0xFF && data[1] == 0xD8) DecodeJpeg(data.data(), data.size(), maxW, maxH, 0, out, keepColors);
    else if (data.size() > 8 && !memcmp(data.data(), "\x89PNG", 4)) DecodePng(data, keepColors, out);
    else if (data.size() > 12 && !memcmp(data.data(), "RIFF", 4) && !memcmp(data.data() + 8, "WEBP", 4)) DecodeWebp(data, firstFrameOnly, keepColors, out);
    else if (data.size() > 6 && !memcmp(data.data(), "GIF8", 4)) DecodeGif(path, firstFrameOnly, out);
    else if (data.size() > 2 && data[0] == 'B' && data[1] == 'M') {
        if (!DecodeBmpBytes(data.data(), data.size(), out)) out.error = "El archivo BMP está dañado o no es compatible";
        out.format = "BMP";
    }
    else if (ext == ".ico") DecodeIco(data, out);
    else if (data.size() > 4 && (!memcmp(data.data(), "II*\0", 4) || !memcmp(data.data(), "MM\0*", 4))) DecodeTiff(path, keepColors, out);
    else if (data.size() > 12 && !memcmp(data.data() + 4, "ftyp", 4)) DecodeHeif(path, maxW, maxH, keepColors, out);
    else out.error = "Formato de imagen no reconocido";
    return out;
}

// A file that could not be read is not a damaged one. It happens with the ones of a phone, of the cloud or of the network
void SayIfUnreadable(const std::string& path, DecodedImage& out) {
    int why = 0;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        std::vector<char> buf(256 * 1024);
        ssize_t n = 0;
        while ((n = read(fd, buf.data(), buf.size())) > 0) {}
        if (n < 0) why = errno;
        close(fd);
    } else {
        why = errno;
    }
    if (why == 0) return;
    out.unreadable = true;
    out.error = why == ENOENT ? "Este archivo ya no está."
              : why == EACCES || why == EPERM ? "No tienes permiso para abrir este archivo."
              : "No se ha podido leer. Si está en un móvil, en la nube o en la red, comprueba la conexión.";
}

DecodedImage DecodeSafely(const std::string& path, int maxW, int maxH, bool firstFrameOnly, bool develop, const std::atomic<bool>* cancel, bool keepColors) {
    DecodedImage out;
    try {
        out = Decode(path, maxW, maxH, firstFrameOnly, develop, cancel, keepColors);
        if (!out.error.empty() && !(cancel && *cancel)) SayIfUnreadable(path, out);
        return out;
    }
    catch (const std::bad_alloc&) {}
    catch (const std::length_error&) {}
    out = DecodedImage();
    out.error = "No hay memoria libre suficiente para esta imagen";
    return out;
}

} // namespace

DecodedImage DecodeImage(const std::string& path, int maxW, int maxH, bool firstFrameOnly, bool develop, const std::atomic<bool>* cancel) {
    return DecodeSafely(path, maxW, maxH, firstFrameOnly, develop, cancel, false);
}

DecodedImage DecodeToSave(const std::string& path) {
    DecodedImage d = DecodeSafely(path, 0, 0, true, false, nullptr, true);
    if (d.hasAlpha && !d.straight) for (ImageFrame& f : d.frames) Unpremultiply(f.rgba);
    d.straight = true;
    return d;
}

void Downscale(const std::vector<uint8_t>& src, int w, int h, int maxW, int maxH,
               std::vector<uint8_t>& dst, int& outW, int& outH) {
    double s = std::min(1.0, std::min((double)maxW / w, (double)maxH / h));
    outW = std::max(1, (int)std::lround(w * s));
    outH = std::max(1, (int)std::lround(h * s));
    if (outW == w && outH == h) { dst = src; return; }
    dst.assign((size_t)outW * outH * 4, 0);
    // Area average: each output pixel covers a box of input pixels
    std::vector<int> x0(outW + 1), y0(outH + 1);
    for (int x = 0; x <= outW; ++x) x0[x] = std::min(w, (int)((long long)x * w / outW));
    for (int y = 0; y <= outH; ++y) y0[y] = std::min(h, (int)((long long)y * h / outH));
    for (int oy = 0; oy < outH; ++oy) {
        int ya = y0[oy], yb = std::max(ya + 1, y0[oy + 1]);
        for (int ox = 0; ox < outW; ++ox) {
            int xa = x0[ox], xb = std::max(xa + 1, x0[ox + 1]);
            uint32_t acc[4] = { 0, 0, 0, 0 };
            uint32_t n = 0;
            for (int y = ya; y < yb && y < h; ++y) {
                const uint8_t* p = &src[((size_t)y * w + xa) * 4];
                for (int x = xa; x < xb && x < w; ++x, p += 4) {
                    acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; acc[3] += p[3]; ++n;
                }
            }
            uint8_t* o = &dst[((size_t)oy * outW + ox) * 4];
            if (n) for (int k = 0; k < 4; ++k) o[k] = (uint8_t)((acc[k] + n / 2) / n);
        }
    }
}
