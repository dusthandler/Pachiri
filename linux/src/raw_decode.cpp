// RAW photos in the Linux version: joins the shared engine (shared/raw_photo.h) with the JPEG decoder.

#include "image_decode.h"
#include "../../shared/raw_photo.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace raw = pachiri_raw;

namespace {

// A JPEG as it is stored, with at least `side` pixels in its longest side
bool DecodeLook(const uint8_t* data, size_t size, int side, raw::Look& out) {
    const raw::JpegSize s = raw::ReadJpegSize(data, size);
    DecodedImage d;
    if (!DecodeJpeg(data, size, s.w >= s.h ? side : 1, s.w >= s.h ? 1 : side, 1, d)) return false;
    out.w = d.width;
    out.h = d.height;
    out.px = std::move(d.frames[0].rgba);
    out.srgb = d.managed;
    return true;
}

// The JPEG inside the RAW, with at least w x h pixels if there is one that big
bool ShowPreview(raw::Photo& photo, int w, int h, DecodedImage& out) {
    raw::Photo::Preview p;
    if (!photo.GetPreview(w, h, p) || !DecodeJpeg(p.data, p.size, w, h, p.orientation, out)) return false;
    if (p.adobeRgb && !out.managed) raw::AdobeToSrgb(out.frames[0].rgba.data(), out.width, out.height, false);
    return true;
}

} // namespace

bool DecodeRaw(const std::string& path, int maxW, int maxH, bool develop, const std::atomic<bool>* cancel, DecodedImage& out) {
    raw::Photo photo(DecodeLook);
    if (!photo.Open(path)) {
        out.error = raw::Library::Get().ok ? "Pachiri no conoce este RAW: puede que esté dañado o que la cámara sea muy nueva"
                                           : "Para ver fotos RAW hace falta LibRaw (paquete libraw)";
        return false;
    }
    const int W = photo.Width(), H = photo.Height();
    const bool small = maxW > 0 && maxH > 0;
    const double scale = small ? std::min({ 1.0, (double)maxW / W, (double)maxH / H }) : 1.0; // to fit in that size
    const int w = (int)std::ceil(W * scale), h = (int)std::ceil(H * scale);
    const bool thumbnail = small && std::max(w, h) <= 320; // for this even the smallest JPEG is good

    bool ok = false;
    if (small ? photo.HasPreview() || thumbnail : !develop && photo.PreviewIsFull()) ok = ShowPreview(photo, w, h, out);
    if (!ok) {
        std::vector<uint8_t> px;
        ok = photo.Develop(scale <= 0.5, false, [&](int pw, int ph) -> uint8_t* {
            try { px.resize((size_t)pw * ph * 4); } catch (const std::bad_alloc&) { return nullptr; }
            out.width = pw;
            out.height = ph;
            return px.data();
        }, cancel);
        if (ok) {
            out.developed = true;
            out.frames.push_back({ std::move(px), 0 });
        } else if (!(cancel && *cancel)) { // damaged: the JPEG is what is left
            raw::Photo again(DecodeLook);
            ok = again.Open(path) && ShowPreview(again, w, h, out);
        }
    }
    if (!ok) { out.error = "Este RAW está dañado o usa una compresión que todavía no se puede leer"; return false; }
    out.format = "RAW";
    out.losslessSource = false;
    out.raw = std::make_shared<raw::Info>(photo.Data());
    out.jpegIsFull = photo.PreviewIsFull();
    out.jpegWidth = photo.PreviewWidth();
    out.jpegHeight = photo.PreviewHeight();
    out.orientation = 1;
    // Developed whole, its own size counts: it can have a few pixels more than the JPEG
    out.fullWidth = out.developed && !small ? out.width : W;
    out.fullHeight = out.developed && !small ? out.height : H;
    out.scaled = out.width != out.fullWidth || out.height != out.fullHeight;
    return true;
}

bool ReadRawJpeg(const std::string& path, std::vector<uint8_t>& jpeg, int& w, int& h, int& orientation) {
    raw::Photo photo(DecodeLook);
    raw::Photo::Preview p;
    if (!photo.Open(path) || !photo.PreviewIsFull() || !photo.GetPreview(photo.Width(), photo.Height(), p)) return false;
    if (p.adobeRgb && !raw::HasColorProfile(p.data, p.size)) return false;
    jpeg.assign(p.data, p.data + p.size);
    w = p.w;
    h = p.h;
    orientation = p.orientation;
    return true;
}
