#include "edit.h"
#include "image_decode.h"

#include <turbojpeg.h>
#include <png.h>
#include <tiffio.h>
#include <webp/encode.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace {

// Orientation as "rotate r quarter turns clockwise, then flip horizontally if f"
struct D4 { int r = 0; bool f = false; };
const D4 kExif[9] = { {0, false}, {0, false}, {0, true}, {2, false}, {2, true}, {1, true}, {1, false}, {3, true}, {3, false} };

int ExifFromD4(D4 d) {
    for (int o = 1; o <= 8; ++o) if (kExif[o].r == d.r && kExif[o].f == d.f) return o;
    return 1;
}

// a first, then b
D4 Compose(D4 a, D4 b) {
    D4 t;
    t.r = ((a.r + (a.f ? -b.r : b.r)) % 4 + 4) % 4;
    t.f = a.f != b.f;
    return t;
}

struct JpegInfo {
    bool valid = false;
    bool hasExif = false;
    size_t exifStart = 0, exifLen = 0;   // whole APP1 segment (marker included)
    size_t orientValueOffset = 0;        // absolute offset of the 2-byte orientation value, 0 if none
    bool bigEndian = false;
    int orientation = 1;
    bool hasMpf = false;                 // Ultra HDR / multi-picture data that a re-encode would drop
};

JpegInfo ParseJpeg(const std::vector<uint8_t>& d) {
    JpegInfo ji;
    if (d.size() < 4 || d[0] != 0xFF || d[1] != 0xD8) return ji;
    ji.valid = true;
    size_t p = 2;
    while (p + 4 <= d.size() && d[p] == 0xFF) {
        uint8_t m = d[p + 1];
        if (m == 0xDA || m == 0xD9) break;
        size_t len = ((size_t)d[p + 2] << 8) | d[p + 3];
        if (p + 2 + len > d.size()) break;
        if (m == 0xE1 && len >= 16 && !memcmp(&d[p + 4], "Exif\0\0", 6) && !ji.hasExif) {
            ji.hasExif = true;
            ji.exifStart = p;
            ji.exifLen = len + 2;
            size_t t = p + 10;
            bool le = d[t] == 'I';
            ji.bigEndian = !le;
            auto u16 = [&](size_t o) -> unsigned { o += t; if (o + 2 > p + 2 + len) return 0; return le ? (d[o] | (d[o + 1] << 8)) : ((d[o] << 8) | d[o + 1]); };
            auto u32 = [&](size_t o) -> size_t { o += t; if (o + 4 > p + 2 + len) return 0;
                return le ? (size_t)(d[o] | (d[o + 1] << 8) | (d[o + 2] << 16) | ((size_t)d[o + 3] << 24))
                          : (size_t)(((size_t)d[o] << 24) | (d[o + 1] << 16) | (d[o + 2] << 8) | d[o + 3]); };
            size_t ifd = u32(4);
            unsigned count = u16(ifd);
            for (unsigned i = 0; i < count && i < 512; ++i) {
                size_t e = ifd + 2 + i * 12;
                if (u16(e) == 0x0112 && u16(e + 2) == 3) {
                    ji.orientValueOffset = t + e + 8;
                    unsigned v = u16(e + 8);
                    ji.orientation = (v >= 1 && v <= 8) ? (int)v : 1;
                }
            }
        }
        if (m == 0xE2 && len >= 8 && !memcmp(&d[p + 4], "MPF\0", 4)) ji.hasMpf = true;
        p += 2 + len;
    }
    return ji;
}

bool WriteFileAtomic(const std::string& path, const std::vector<uint8_t>& data, std::string& err) {
    std::string tmp = path + ".pachiri_tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { err = "No se pudo escribir en esta carpeta"; return false; }
        f.write(reinterpret_cast<const char*>(data.data()), (std::streamsize)data.size());
        if (!f) { err = "No se pudo escribir el archivo (¿disco lleno?)"; fs::remove(tmp); return false; }
    }
    std::error_code ec;
    // Keep the original's permissions
    if (fs::exists(path, ec)) fs::permissions(tmp, fs::status(path, ec).permissions(), ec);
    fs::rename(tmp, path, ec);
    if (ec) { err = "No se pudo reemplazar el archivo"; fs::remove(tmp, ec); return false; }
    return true;
}

fs::path MakeCopyPath(const fs::path& orig, const std::string& ext, bool cropped) {
    std::string suffix = cropped ? "_recorte" : "_editado";
    fs::path dir = orig.parent_path();
    std::string stem = orig.stem().string();
    fs::path p = dir / (stem + suffix + ext);
    int idx = 2;
    std::error_code ec;
    while (fs::exists(p, ec)) p = dir / (stem + suffix + "_" + std::to_string(idx++) + ext);
    return p;
}

// Straight (not premultiplied) RGBA, transformed and cropped. With a profile, the colors are the ones of the original file
// and have to be written with it; without one, they are sRGB
bool RenderPixels(const SaveRequest& req, std::vector<uint8_t>& out, int& w, int& h, bool& alpha, color::Profile& profile, std::string& err) {
    DecodedImage d = req.pixels ? *req.pixels : DecodeToSave(req.path); // the first ones are of a RAW: without alpha
    if (!d.error.empty() || d.frames.empty()) { err = d.error.empty() ? "No se pudo leer la imagen" : d.error; return false; }
    std::vector<uint8_t> px = std::move(d.frames[0].rgba);
    w = d.width; h = d.height;
    alpha = d.hasAlpha;
    profile = std::move(d.profile);
    // rotation then horizontal flip (as shown on screen)
    int r = ((req.rotationSteps % 4) + 4) % 4;
    if (r || req.flipH) {
        int nw = (r % 2) ? h : w, nh = (r % 2) ? w : h;
        std::vector<uint8_t> o((size_t)nw * nh * 4);
        const uint32_t* s = reinterpret_cast<const uint32_t*>(px.data());
        uint32_t* t = reinterpret_cast<uint32_t*>(o.data());
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            int dx, dy;
            switch (r) {
            case 1: dx = h - 1 - y; dy = x; break;
            case 2: dx = w - 1 - x; dy = h - 1 - y; break;
            case 3: dx = y; dy = w - 1 - x; break;
            default: dx = x; dy = y; break;
            }
            if (req.flipH) dx = nw - 1 - dx;
            t[(size_t)dy * nw + dx] = s[(size_t)y * w + x];
        }
        px.swap(o);
        w = nw; h = nh;
    }
    if (req.hasCrop) {
        int cx = std::clamp(req.cropX, 0, w - 1), cy = std::clamp(req.cropY, 0, h - 1);
        int cw = std::clamp(req.cropW, 1, w - cx), ch = std::clamp(req.cropH, 1, h - cy);
        std::vector<uint8_t> o((size_t)cw * ch * 4);
        for (int y = 0; y < ch; ++y) memcpy(&o[(size_t)y * cw * 4], &px[((size_t)(cy + y) * w + cx) * 4], (size_t)cw * 4);
        px.swap(o);
        w = cw; h = ch;
    }
    out.swap(px);
    return true;
}

bool EncodeJpeg(const std::vector<uint8_t>& px, int w, int h, std::vector<uint8_t>& out) {
    tjhandle tj = tjInitCompress();
    if (!tj) return false;
    unsigned char* buf = nullptr;
    unsigned long size = 0;
    int rc = tjCompress2(tj, px.data(), w, 0, h, TJPF_RGBA, &buf, &size, TJSAMP_420, 95, TJFLAG_ACCURATEDCT);
    if (rc == 0) out.assign(buf, buf + size);
    tjFree(buf);
    tjDestroy(tj);
    return rc == 0;
}

// Puts the profile in a JPEG that has just been made
void AddProfile(std::vector<uint8_t>& jpeg, const color::Profile& profile) {
    const size_t kMost = 65535 - 16; // that a piece can have
    const size_t count = (profile.size() + kMost - 1) / kMost;
    if (count == 0 || count > 255) return;
    std::vector<uint8_t> pieces;
    for (size_t i = 0; i < count; ++i) {
        const size_t from = i * kMost, n = std::min(kMost, profile.size() - from), len = n + 16;
        const uint8_t head[] = { 0xFF, 0xE2, (uint8_t)(len >> 8), (uint8_t)len, 'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0,
                                 (uint8_t)(i + 1), (uint8_t)count };
        pieces.insert(pieces.end(), head, head + sizeof(head));
        pieces.insert(pieces.end(), profile.begin() + from, profile.begin() + from + n);
    }
    jpeg.insert(jpeg.begin() + 2, pieces.begin(), pieces.end());
}

// Apart, without anything that has to be destroyed: libpng leaves with a jump when something fails
bool WritePng(png_structp png, png_infop info, const uint8_t* px, int w, int h, bool alpha, const color::Profile& profile, std::vector<uint8_t>& out) {
    if (setjmp(png_jmpbuf(png))) return false;
    png_set_write_fn(png, &out, [](png_structp p, png_bytep data, size_t n) {
        auto& to = *static_cast<std::vector<uint8_t>*>(png_get_io_ptr(p));
        to.insert(to.end(), data, data + n);
    }, [](png_structp) {});
    png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8, alpha ? PNG_COLOR_TYPE_RGB_ALPHA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_set_benign_errors(png, 1); // a profile that libpng does not like is left out
    if (profile.empty()) png_set_sRGB(png, info, PNG_sRGB_INTENT_PERCEPTUAL);
    else png_set_iCCP(png, info, "ICC", PNG_COMPRESSION_TYPE_BASE, profile.data(), (png_uint_32)profile.size());
    png_write_info(png, info);
    if (!alpha) png_set_filler(png, 0, PNG_FILLER_AFTER); // the fourth byte is not written
    for (int y = 0; y < h; ++y) png_write_row(png, px + (size_t)y * w * 4);
    png_write_end(png, info);
    return true;
}

bool EncodePng(const std::vector<uint8_t>& px, int w, int h, bool alpha, const color::Profile& profile, std::vector<uint8_t>& out) {
    out.clear();
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, [](png_structp p, png_const_charp) { png_longjmp(p, 1); },
                                              [](png_structp, png_const_charp) {});
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    const bool ok = info && WritePng(png, info, px.data(), w, h, alpha, profile, out);
    png_destroy_write_struct(&png, &info);
    return ok;
}

// The profile goes in a chunk of its own, after a header (VP8X) that says that there is one
void AddWebpProfile(std::vector<uint8_t>& webp, int w, int h, bool alpha, const color::Profile& profile) {
    if (profile.empty() || webp.size() < 20 || memcmp(&webp[8], "WEBP", 4)) return;
    auto put = [](std::vector<uint8_t>& v, uint32_t n, int bytes) { for (int i = 0; i < bytes; ++i) v.push_back((uint8_t)(n >> (8 * i))); };
    std::vector<uint8_t> out(webp.begin(), webp.begin() + 12);
    size_t rest = 12;
    uint32_t flags = alpha ? 0x10 : 0;
    if (!memcmp(&webp[12], "VP8X", 4)) { flags = webp[20]; rest = 30; }
    out.insert(out.end(), { 'V', 'P', '8', 'X' });
    put(out, 10, 4);
    put(out, flags | 0x20, 4);
    put(out, (uint32_t)w - 1, 3);
    put(out, (uint32_t)h - 1, 3);
    out.insert(out.end(), { 'I', 'C', 'C', 'P' });
    put(out, (uint32_t)profile.size(), 4);
    out.insert(out.end(), profile.begin(), profile.end());
    if (profile.size() % 2) out.push_back(0);
    out.insert(out.end(), webp.begin() + rest, webp.end());
    const uint32_t size = (uint32_t)out.size() - 8;
    for (int i = 0; i < 4; ++i) out[4 + (size_t)i] = (uint8_t)(size >> (8 * i));
    webp.swap(out);
}

bool EncodeBmp(const std::vector<uint8_t>& px, int w, int h, bool alpha, std::vector<uint8_t>& out) {
    int bpp = alpha ? 32 : 24;
    size_t row = ((size_t)w * (bpp / 8) + 3) & ~(size_t)3;
    size_t dataSize = row * h;
    out.assign(54 + dataSize, 0);
    auto put32 = [&](size_t o, uint32_t v) { memcpy(&out[o], &v, 4); };
    out[0] = 'B'; out[1] = 'M';
    put32(2, (uint32_t)out.size()); put32(10, 54); put32(14, 40);
    put32(18, (uint32_t)w); put32(22, (uint32_t)h);
    out[26] = 1; out[28] = (uint8_t)bpp;
    put32(34, (uint32_t)dataSize);
    for (int y = 0; y < h; ++y) {
        uint8_t* d = &out[54 + (size_t)(h - 1 - y) * row];
        for (int x = 0; x < w; ++x) {
            const uint8_t* s = &px[((size_t)y * w + x) * 4];
            *d++ = s[2]; *d++ = s[1]; *d++ = s[0];
            if (alpha) *d++ = s[3];
        }
    }
    return true;
}

bool WriteTiff(const std::string& path, const std::vector<uint8_t>& px, int w, int h, bool alpha, const color::Profile& profile, std::string& err) {
    std::string tmp = path + ".pachiri_tmp";
    TIFF* t = TIFFOpen(tmp.c_str(), "w");
    if (!t) { err = "No se pudo escribir en esta carpeta"; return false; }
    int spp = alpha ? 4 : 3;
    TIFFSetField(t, TIFFTAG_IMAGEWIDTH, (uint32_t)w);
    TIFFSetField(t, TIFFTAG_IMAGELENGTH, (uint32_t)h);
    TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, spp);
    TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_ADOBE_DEFLATE);
    TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(t, 0));
    if (alpha) { uint16_t ex = EXTRASAMPLE_UNASSALPHA; TIFFSetField(t, TIFFTAG_EXTRASAMPLES, 1, &ex); }
    if (!profile.empty()) TIFFSetField(t, TIFFTAG_ICCPROFILE, (uint32_t)profile.size(), profile.data());
    std::vector<uint8_t> row((size_t)w * spp);
    bool ok = true;
    for (int y = 0; y < h && ok; ++y) {
        for (int x = 0; x < w; ++x) memcpy(&row[(size_t)x * spp], &px[((size_t)y * w + x) * 4], spp);
        ok = TIFFWriteScanline(t, row.data(), y, 0) >= 0;
    }
    TIFFClose(t);
    std::error_code ec;
    if (!ok) { fs::remove(tmp, ec); err = "No se pudo escribir el TIFF"; return false; }
    if (fs::exists(path, ec)) fs::permissions(tmp, fs::status(path, ec).permissions(), ec);
    fs::rename(tmp, path, ec);
    if (ec) { fs::remove(tmp, ec); err = "No se pudo reemplazar el archivo"; return false; }
    return true;
}

enum class Kind { Jpeg, Png, Bmp, Tiff, Webp, PngCopy, RawCopy };
bool OnlyCopy(Kind k) { return k == Kind::PngCopy || k == Kind::RawCopy; }

Kind KindFor(const SaveRequest& req) {
    if (req.raw) return Kind::RawCopy;
    if (req.animated) return Kind::PngCopy; // never destroy an animation
    if (req.format == "JPEG") return Kind::Jpeg;
    if (req.format == "PNG") return Kind::Png;
    if (req.format == "BMP") return Kind::Bmp;
    if (req.format == "TIFF") return Kind::Tiff;
    if (req.format == "WebP") return Kind::Webp;
    return Kind::PngCopy;
}

} // namespace

SaveAnalysis AnalyzeSave(const SaveRequest& req) {
    SaveAnalysis a;
    Kind k = KindFor(req);
    a.onlyCopy = OnlyCopy(k);
    std::string losses;
    if (k == Kind::Jpeg) {
        std::vector<uint8_t> bytes;
        JpegInfo ji;
        if (ReadFileBytes(req.path, bytes)) ji = ParseJpeg(bytes);
        a.lossless = !req.hasCrop && ji.valid && (ji.orientValueOffset != 0 || !ji.hasExif);
        if (!a.lossless) {
            losses += "• La foto JPEG se volverá a comprimir: pierde un poco de calidad cada vez que se guarda así.\n";
            if (ji.hasMpf) losses += "• Se perderá la información HDR (Ultra HDR) o las imágenes extra que lleva dentro.\n";
        }
    }
    if (k == Kind::Webp) {
        DecodedImage d = DecodeImage(req.path, 64, 64, true);
        if (!d.losslessSource) losses += "• La imagen WebP se volverá a comprimir: pierde un poco de calidad.\n";
    }
    if (k == Kind::Tiff && req.pageCount > 1)
        losses += "• El archivo tiene " + std::to_string(req.pageCount) + " páginas y solo se guardará la que estás viendo.\n";
    while (!losses.empty() && losses.back() == '\n') losses.pop_back();
    a.lossText = losses;
    return a;
}

SaveResult SaveImageEdit(const SaveRequest& req) {
    SaveResult res;
    Kind k = KindFor(req);
    fs::path orig(req.path);
    bool overwrite = req.overwrite && !OnlyCopy(k);
    std::string ext = k == Kind::PngCopy ? ".png" : k == Kind::RawCopy ? ".jpg" : orig.extension().string();
    std::string target = overwrite ? req.path : MakeCopyPath(orig, ext, req.hasCrop).string();

    // JPEG rotate/flip without crop: change only the EXIF orientation (lossless and instant)
    if (k == Kind::Jpeg && !req.hasCrop) {
        std::vector<uint8_t> bytes;
        if (!ReadFileBytes(req.path, bytes)) { res.error = "No se pudo leer el archivo"; return res; }
        JpegInfo ji = ParseJpeg(bytes);
        if (ji.valid && (ji.orientValueOffset || !ji.hasExif)) {
            D4 user{ ((req.rotationSteps % 4) + 4) % 4, req.flipH };
            int o = ExifFromD4(Compose(kExif[ji.orientation], user));
            if (ji.orientValueOffset) {
                bytes[ji.orientValueOffset] = ji.bigEndian ? 0 : (uint8_t)o;
                bytes[ji.orientValueOffset + 1] = ji.bigEndian ? (uint8_t)o : 0;
            } else {
                // No EXIF block yet: add a minimal one with just the orientation
                const uint8_t app1[] = { 0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 0x2A, 0, 0, 0, 8,
                                         0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, (uint8_t)o, 0, 0, 0, 0, 0, 0 };
                bytes.insert(bytes.begin() + 2, app1, app1 + sizeof(app1));
            }
            if (!WriteFileAtomic(target, bytes, res.error)) return res;
            res.ok = true;
            res.lossless = true;
            res.savedPath = target;
            return res;
        }
    }

    std::vector<uint8_t> px;
    int w = 0, h = 0;
    bool alpha = false;
    color::Profile profile;

    // RAW only turned, and seen through the camera's JPEG: the copy is that same JPEG, with nothing lost
    if (k == Kind::RawCopy && !req.hasCrop && !(req.pixels && req.pixels->developed)) {
        std::vector<uint8_t> jpeg;
        int o = 1;
        if (ReadRawJpeg(req.path, jpeg, w, h, o)) {
            o = ExifFromD4(Compose(kExif[o], D4{ ((req.rotationSteps % 4) + 4) % 4, req.flipH }));
            if (!WriteFileAtomic(target, pachiri_raw::WithExif(jpeg.data(), jpeg.size(), pachiri_raw::ExifBlock(*req.raw, w, h, o)), res.error)) return res;
            res.ok = res.lossless = true;
            res.savedPath = target;
            return res;
        }
    }

    if (!RenderPixels(req, px, w, h, alpha, profile, res.error)) return res;
    std::vector<uint8_t> data;
    bool ok = false;
    switch (k) {
    case Kind::Jpeg: {
        ok = EncodeJpeg(px, w, h, data);
        if (ok) AddProfile(data, profile);
        // Keep the camera metadata: copy the original EXIF block, with the orientation reset to normal
        std::vector<uint8_t> src;
        if (ok && ReadFileBytes(req.path, src)) {
            JpegInfo ji = ParseJpeg(src);
            if (ji.hasExif) {
                std::vector<uint8_t> app1(src.begin() + ji.exifStart, src.begin() + ji.exifStart + ji.exifLen);
                if (ji.orientValueOffset) {
                    size_t o = ji.orientValueOffset - ji.exifStart;
                    app1[o] = ji.bigEndian ? 0 : 1;
                    app1[o + 1] = ji.bigEndian ? 1 : 0;
                }
                data.insert(data.begin() + 2, app1.begin(), app1.end());
            }
        }
        break;
    }
    case Kind::RawCopy:
        ok = EncodeJpeg(px, w, h, data);
        if (ok) data = pachiri_raw::WithExif(data.data(), data.size(), pachiri_raw::ExifBlock(*req.raw, w, h, 1));
        break;
    case Kind::Png: case Kind::PngCopy: ok = EncodePng(px, w, h, alpha, profile, data); break;
    case Kind::Bmp: ok = EncodeBmp(px, w, h, alpha, data); break;
    case Kind::Webp: {
        DecodedImage d = DecodeImage(req.path, 64, 64, true);
        uint8_t* out = nullptr;
        size_t n = d.losslessSource ? WebPEncodeLosslessRGBA(px.data(), w, h, w * 4, &out)
                                    : WebPEncodeRGBA(px.data(), w, h, w * 4, 92.0f, &out);
        if (n) { data.assign(out, out + n); AddWebpProfile(data, w, h, alpha, profile); ok = true; }
        WebPFree(out);
        break;
    }
    case Kind::Tiff:
        if (!WriteTiff(target, px, w, h, alpha, profile, res.error)) return res;
        res.ok = true;
        res.savedPath = target;
        return res;
    }
    if (!ok) { res.error = "No se pudo codificar la imagen"; return res; }
    if (!WriteFileAtomic(target, data, res.error)) return res;
    res.ok = true;
    res.savedPath = target;
    return res;
}
