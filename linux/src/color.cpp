#include "color.h"
#include "../../shared/pixels.h"

#include <lcms2.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>

namespace color {
namespace {

// ------------------------------------------------------------------------------------------------ the library
#define PACHIRI_LCMS_FUNCS(X) \
    X(cmsOpenProfileFromMem) X(cmsCloseProfile) X(cmsCreate_sRGBProfile) X(cmsCreateTransform) X(cmsDeleteTransform) \
    X(cmsDoTransform) X(cmsCreateRGBProfile) X(cmsSaveProfileToMem) X(cmsBuildParametricToneCurve) X(cmsFreeToneCurve)

struct Library {
#define X(fn) decltype(&::fn) fn = nullptr;
    PACHIRI_LCMS_FUNCS(X)
#undef X
    bool ok = false;

    static const Library& Get() {
        static const Library lib;
        return lib;
    }

private:
    Library() {
        void* h = dlopen("liblcms2.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!h) return;
#define X(fn) fn = reinterpret_cast<decltype(fn)>(dlsym(h, #fn)); if (!fn) return;
        PACHIRI_LCMS_FUNCS(X)
#undef X
        ok = true;
    }
};

// ------------------------------------------------------------------------------------------------ reading a profile
uint32_t U32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
double Fixed(const uint8_t* p) { return (int32_t)U32(p) / 65536.0; }

struct Tag { const uint8_t* data = nullptr; size_t size = 0; };

Tag Find(const Profile& p, const char* name) {
    const uint32_t count = std::min(U32(&p[128]), 200u);
    for (size_t i = 0; i < count; ++i) {
        const size_t e = 132 + i * 12;
        if (e + 12 > p.size()) break;
        if (memcmp(&p[e], name, 4)) continue;
        const size_t from = U32(&p[e + 4]), size = U32(&p[e + 8]);
        if (from > p.size() || size > p.size() - from || size < 12) break;
        return { &p[from], size };
    }
    return {};
}

// Light that a tone curve gives to a value, both 0..1. Negative: this curve is not understood
double Light(const Tag& t, double v) {
    if (!t.data) return -1;
    if (!memcmp(t.data, "curv", 4)) {
        const uint32_t n = U32(t.data + 8);
        if (n == 0) return v;
        if (12 + (size_t)n * 2 > t.size) return -1;
        auto entry = [&](size_t i) { return (double)(t.data[12 + i * 2] << 8 | t.data[13 + i * 2]); };
        if (n == 1) return std::pow(v, entry(0) / 256.0);
        const double at = v * (n - 1);
        const size_t i = std::min((size_t)at, (size_t)n - 2);
        return (entry(i) + (entry(i + 1) - entry(i)) * (at - (double)i)) / 65535.0;
    }
    if (!memcmp(t.data, "para", 4)) {
        static const int kParams[5] = { 1, 3, 4, 5, 7 };
        const int type = t.data[8] << 8 | t.data[9];
        if (type > 4 || 12 + (size_t)kParams[type] * 4 > t.size) return -1;
        double k[7] = { 1, 1, 0, 0, 0, 0, 0 }; // g a b c d e f
        for (int i = 0; i < kParams[type]; ++i) k[i] = Fixed(t.data + 12 + i * 4);
        const double curve = std::pow(std::max(0.0, k[1] * v + k[2]), k[0]);
        switch (type) {
        case 0: return std::pow(v, k[0]);
        case 1: return v >= -k[2] / k[1] ? curve : 0;
        case 2: return v >= -k[2] / k[1] ? curve + k[3] : k[3];
        case 3: return v >= k[4] ? curve : k[3] * v;
        default: return v >= k[4] ? curve + k[5] : k[3] * v + k[6];
        }
    }
    return -1;
}

// The whole curve, for the 256 values there are. If its black gives some light, it is taken as black all the same (black
// point compensation). False if the curve is not understood
bool Lights(const Tag& t, float (&out)[256]) {
    const double black = Light(t, 0);
    if (!(black >= 0 && black < 0.5)) return false;
    for (int v = 0; v < 256; ++v) {
        const double l = Light(t, v / 255.0);
        if (!(l >= 0)) return false;
        out[v] = (float)std::clamp((l - black) / (1 - black), 0.0, 1.0);
    }
    return true;
}

bool CurveIsSrgb(const Tag& t) {
    for (int i = 1; i <= 16; ++i) {
        const double light = Light(t, i / 16.0);
        // Compared as they are seen, not as light: a step and a half of the 255 there are is the most they can differ
        if (light < 0 || std::fabs(pachiri::LinearToSrgb((float)std::min(light, 1.0)) - i / 16.0) > 1.5 / 255) return false;
    }
    return true;
}

bool Mentions(const Profile& p, const char* tag, const std::string& text) {
    const Tag t = Find(p, tag);
    if (!t.data) return false;
    std::string s; // plain or UTF-16: without the zeros they read the same
    for (size_t i = 0; i < t.size; ++i) if (t.data[i]) s += (char)t.data[i];
    return s.find(text) != std::string::npos;
}

// ------------------------------------------------------------------------------------------------ converting
// Almost all the profiles of photos are three colors and the curve of each: for those there is no need of the library
bool ConvertRgb(const Profile& p, uint8_t* px, int w, int h) {
    static const char* const kColors[3] = { "rXYZ", "gXYZ", "bXYZ" };
    static const char* const kCurves[3] = { "rTRC", "gTRC", "bTRC" };
    static const double kFromXyz[9] = { 3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415, 0.0334540, 0.0719453, -0.2289914, 1.4052427 };
    if (Find(p, "A2B0").data) return false;
    float light[3][256], m[9];
    for (int c = 0; c < 3; ++c) {
        const Tag color = Find(p, kColors[c]);
        if (!color.data || color.size < 20 || !Lights(Find(p, kCurves[c]), light[c])) return false;
        for (int out = 0; out < 3; ++out) {
            double sum = 0;
            for (int k = 0; k < 3; ++k) sum += kFromXyz[out * 3 + k] * Fixed(color.data + 8 + k * 4);
            m[out * 3 + c] = (float)sum;
        }
    }
    for (int out = 0; out < 3; ++out) { // what is white stays white, whatever has been lost in the rounding
        const float sum = m[out * 3] + m[out * 3 + 1] + m[out * 3 + 2];
        if (!(sum > 0.5f)) return false;
        for (int c = 0; c < 3; ++c) m[out * 3 + c] /= sum;
    }
    const auto convert = std::make_unique<pachiri::RgbToSrgb>(light, m);
    convert->Convert(px, w, h, false);
    return true;
}

bool ConvertGray(const Profile& p, uint8_t* px, int w, int h) {
    float light[256];
    if (!Lights(Find(p, "kTRC"), light)) return false;
    uint8_t to[256];
    for (int v = 0; v < 256; ++v) to[v] = (uint8_t)std::lround(255.0f * pachiri::LinearToSrgb(light[v]));
    for (uint8_t *q = px, *end = px + (size_t)w * h * 4; q != end; q += 4) q[0] = q[1] = q[2] = to[q[0]];
    return true;
}

using Transform = std::shared_ptr<void>;

Transform Make(const Profile& p, Space space) {
    const Library& lcms = Library::Get();
    cmsHPROFILE from = lcms.cmsOpenProfileFromMem(p.data(), (cmsUInt32Number)p.size());
    if (!from) return nullptr;
    cmsHPROFILE to = lcms.cmsCreate_sRGBProfile();
    const cmsUInt32Number format = space == Space::Gray ? COLORSPACE_SH(PT_GRAY) | EXTRA_SH(3) | CHANNELS_SH(1) | BYTES_SH(1)
                                 : space == Space::Cmyk ? TYPE_CMYK_8_REV : TYPE_RGBA_8;
    // Without a cache, several threads can use it at the same time
    cmsHTRANSFORM t = to ? lcms.cmsCreateTransform(from, format, to, TYPE_RGBA_8, INTENT_RELATIVE_COLORIMETRIC,
                                                   cmsFLAGS_NOCACHE | cmsFLAGS_BLACKPOINTCOMPENSATION) : nullptr;
    if (to) lcms.cmsCloseProfile(to);
    lcms.cmsCloseProfile(from);
    if (!t) return nullptr;
    return Transform(t, [](void* x) { Library::Get().cmsDeleteTransform(x); });
}

// The photos of a folder usually have the same profile, and preparing a CMYK one takes longer than using it
Transform Ready(const Profile& p, Space space) {
    static std::mutex mu;
    static std::array<std::pair<Profile, Transform>, 3> last;
    std::lock_guard<std::mutex> lk(mu);
    for (size_t i = 0; i < last.size(); ++i) {
        if (last[i].first != p) continue;
        std::rotate(last.begin(), last.begin() + i, last.begin() + i + 1);
        return last[0].second;
    }
    std::rotate(last.begin(), last.end() - 1, last.end());
    last[0] = { p, Make(p, space) };
    return last[0].second;
}

} // namespace

Space SpaceOf(const Profile& p) {
    if (p.size() < 132 || memcmp(&p[36], "acsp", 4)) return Space::Unknown;
    if (!memcmp(&p[16], "CMYK", 4)) return Space::Cmyk;
    if (!memcmp(&p[16], "GRAY", 4)) return CurveIsSrgb(Find(p, "kTRC")) ? Space::Srgb : Space::Gray;
    if (memcmp(&p[16], "RGB ", 4)) return Space::Unknown;

    const Tag r = Find(p, "rXYZ"), g = Find(p, "gXYZ"), b = Find(p, "bXYZ");
    if (!r.data || !g.data || !b.data || r.size < 20 || g.size < 20 || b.size < 20 || Find(p, "A2B0").data)
        return Mentions(p, "desc", "sRGB") ? Space::Srgb : Space::Rgb; // made of tables
    static const double kWhite[3] = { 0.9642, 1.0, 0.8249 };
    static const double kSrgb[3][3] = { { 0.4361, 0.2225, 0.0139 }, { 0.3851, 0.7169, 0.0971 }, { 0.1431, 0.0606, 0.7141 } };
    const uint8_t* const xyz[3] = { r.data + 8, g.data + 8, b.data + 8 };
    bool same = true;
    for (int k = 0; k < 3; ++k) {
        double sum = 0;
        for (int c = 0; c < 3; ++c) {
            const double v = Fixed(xyz[c] + k * 4);
            sum += v;
            same = same && std::fabs(v - kSrgb[c][k]) < 0.003;
        }
        // The three colors together have to give white. If they do not, the profile is wrong and believing it would
        // tint the photo: browsers do not believe it either
        if (std::fabs(sum - kWhite[k]) > (k == 2 ? 0.04 : 0.02)) return Space::Unknown;
    }
    for (const char* curve : { "rTRC", "gTRC", "bTRC" }) same = same && CurveIsSrgb(Find(p, curve));
    return same ? Space::Srgb : Space::Rgb;
}

bool ToSrgb(const Profile& p, uint8_t* px, int w, int h) {
    const Space space = SpaceOf(p);
    if (space == Space::Srgb) return true;
    if (space == Space::Rgb && ConvertRgb(p, px, w, h)) return true;
    if (space == Space::Gray && ConvertGray(p, px, w, h)) return true;
    if (space == Space::Unknown || !Library::Get().ok) return false;
    const Transform t = Ready(p, space);
    if (!t) return false;
    pachiri::ParallelRows(h, [&](int from, int to) {
        for (int y = from; y < to; ++y) {
            uint8_t* row = px + (size_t)y * w * 4;
            Library::Get().cmsDoTransform(t.get(), row, row, (cmsUInt32Number)w);
            if (space == Space::Cmyk) for (int x = 0; x < w; ++x) row[(size_t)x * 4 + 3] = 255; // the ink was there
        }
    });
    return true;
}

static Profile Build(const Chromaticities& c, int type, const double* params) {
    const Library& lcms = Library::Get();
    if (!lcms.ok) return {};
    cmsToneCurve* curve = lcms.cmsBuildParametricToneCurve(nullptr, type, params);
    if (!curve) return {};
    const cmsCIExyY white = { c.xy[0], c.xy[1], 1 };
    const cmsCIExyYTRIPLE rgb = { { c.xy[2], c.xy[3], 1 }, { c.xy[4], c.xy[5], 1 }, { c.xy[6], c.xy[7], 1 } };
    cmsToneCurve* const curves[3] = { curve, curve, curve };
    cmsHPROFILE h = lcms.cmsCreateRGBProfile(&white, &rgb, curves);
    lcms.cmsFreeToneCurve(curve);
    if (!h) return {};
    Profile out;
    cmsUInt32Number size = 0;
    if (lcms.cmsSaveProfileToMem(h, nullptr, &size) && size) {
        out.resize(size);
        if (!lcms.cmsSaveProfileToMem(h, out.data(), &size)) out.clear();
    }
    lcms.cmsCloseProfile(h);
    return out;
}

static const double kSrgbCurve[5] = { 2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045 };
static const Chromaticities kBt709 = { { 0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06 } };

Profile FromCicp(int primaries, int transfer) {
    static const Chromaticities kP3 = { { 0.3127, 0.3290, 0.680, 0.320, 0.265, 0.690, 0.150, 0.060 } };
    static const Chromaticities kDciP3 = { { 0.314, 0.351, 0.680, 0.320, 0.265, 0.690, 0.150, 0.060 } };
    static const Chromaticities kBt2020 = { { 0.3127, 0.3290, 0.708, 0.292, 0.170, 0.797, 0.131, 0.046 } };
    const Chromaticities* c = primaries == 12 ? &kP3 : primaries == 11 ? &kDciP3 : primaries == 9 ? &kBt2020 : primaries == 1 ? &kBt709 : nullptr;
    if (!c) return {};
    switch (transfer) {
    case 1: case 6: case 14: case 15: // the ones of television, which are looked at as sRGB
    case 13: return c == &kBt709 ? Profile{} : Build(*c, 4, kSrgbCurve);
    case 4: { const double g = 2.2; return c == &kBt709 ? Profile{} : Build(*c, 1, &g); }
    case 5: { const double g = 2.8; return Build(*c, 1, &g); }
    case 8: { const double g = 1.0; return Build(*c, 1, &g); }
    default: return {}; // HDR (PQ, HLG) needs more than a profile
    }
}

Profile FromGamma(double gamma, const Chromaticities* c) {
    if (!(gamma >= 0.2 && gamma <= 10)) return {};
    const bool usual = std::fabs(gamma - 2.2) < 0.05; // what programs write to say sRGB
    if (c) {
        bool same = true;
        for (int i = 0; i < 8; ++i) {
            if (!(c->xy[i] > 0 && c->xy[i] < 1)) return {};
            same = same && std::fabs(c->xy[i] - kBt709.xy[i]) < 0.005;
        }
        if (same) c = nullptr;
    }
    if (!c && usual) return {};
    return usual ? Build(*c, 4, kSrgbCurve) : Build(c ? *c : kBt709, 1, &gamma);
}

} // namespace color
