#pragma once

// Work on pixels that both versions of Pachiri share: splitting it among the cores of the processor, and the colors of
// the JPEGs of the cameras.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define PACHIRI_SSE2
#endif

namespace pachiri {

inline unsigned WorkerCount() { return std::clamp(std::thread::hardware_concurrency(), 1u, 8u); }

// Splits rows [0, n) among the processor's cores
template <typename F>
inline void ParallelRows(int n, F&& rows) {
    const int parts = (std::min)((int)WorkerCount(), (std::max)(1, n / 64));
    std::vector<std::thread> threads;
    for (int i = 1; i < parts; ++i) {
        threads.emplace_back([&, i] {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // never in the way of the window
#endif
            rows((int)((int64_t)n * i / parts), (int)((int64_t)n * (i + 1) / parts));
        });
    }
    rows(0, (int)((int64_t)n / parts));
    for (std::thread& t : threads) t.join();
}

inline float SrgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
inline float LinearToSrgb(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }

// The JPEG carries a color profile: whoever knows how to use it does not have to guess
inline bool HasColorProfile(const uint8_t* d, size_t n) {
    for (size_t p = 2; p + 18 < n && d[p] == 0xFF && d[p + 1] != 0xDA;) {
        if (d[p + 1] == 0xE2 && !memcmp(d + p + 4, "ICC_PROFILE", 11)) return true;
        p += d[p + 1] == 0xFF ? 1 : 2 + (((size_t)d[p + 2] << 8) | d[p + 3]);
    }
    return false;
}

// Cameras can save their JPEG in Adobe RGB without putting that profile inside: only its EXIF data says so, with the
// color space "not calibrated" and the interoperability rule R03 of the DCF standard (some write a 2 as color space).
inline bool ExifSaysAdobeRgb(const uint8_t* d, size_t n) {
    for (size_t p = 2; p + 18 < n && d[p] == 0xFF && d[p + 1] != 0xDA;) {
        if (d[p + 1] == 0xFF) { ++p; continue; }
        const size_t len = ((size_t)d[p + 2] << 8) | d[p + 3];
        if (d[p + 1] != 0xE1 || len < 16 || memcmp(d + p + 4, "Exif\0\0", 6)) { p += 2 + len; continue; }

        const uint8_t* t = d + p + 10; // everything is measured from here
        const size_t end = (std::min)(len - 8, n - (p + 10));
        const bool le = t[0] == 'I';
        auto u16 = [&](size_t o) -> uint32_t { return o + 2 > end ? 0u : le ? (uint32_t)(t[o] | t[o + 1] << 8) : (uint32_t)(t[o] << 8 | t[o + 1]); };
        auto u32 = [&](size_t o) -> uint32_t { return le ? u16(o) | u16(o + 2) << 16 : u16(o) << 16 | u16(o + 2); };
        // Where the value of a tag is, or 0
        auto find = [&](uint32_t dir, uint32_t tag) -> size_t {
            if (dir < 8) return 0;
            for (uint32_t i = 0, count = (std::min)(u16(dir), 512u); i < count; ++i) {
                const size_t e = (size_t)dir + 2 + (size_t)i * 12;
                if (e + 12 > end) return 0;
                if (u16(e) == tag) return e + 8;
            }
            return 0;
        };
        const size_t exif = find(u32(4), 0x8769);
        const size_t space = exif ? find(u32(exif), 0xA001) : 0;
        if (!space) return false;
        if (u16(space) == 2) return true;
        const size_t rules = u16(space) == 0xFFFF ? find(u32(exif), 0xA005) : 0;
        const size_t name = rules ? find(u32(rules), 1) : 0;
        return name && !memcmp(t + name, "R03", 3);
    }
    return false;
}

// From the RGB of another kind of screen or camera to sRGB, 4 bytes per pixel. It is exact to less than one of the 255
// steps, and several times faster than a color management library.
class RgbToSrgb {
public:
    // light: what each value of each channel is worth, 0..1. m: how that light is shared among the channels of sRGB, by rows
    RgbToSrgb(const float (&light)[3][256], const float (&m)[9]) {
        for (int c = 0; c < 3; ++c) {
            for (int v = 0; v < 256; ++v) {
                for (int out = 0; out < 3; ++out) add_[c][v][out] = light[c][v] * m[out * 3 + c] * kSteps;
                add_[c][v][3] = 0;
            }
        }
    }
    void Convert(uint8_t* px, int w, int h, bool bgr) const {
        const uint8_t* const coded = Coded();
        const int ri = bgr ? 2 : 0, bi = bgr ? 0 : 2;
        ParallelRows(h, [&](int from, int to) {
            for (uint8_t *q = px + (size_t)from * w * 4, *end = px + (size_t)to * w * 4; q != end; q += 4) {
                const float *r = add_[0][q[ri]], *g = add_[1][q[1]], *b = add_[2][q[bi]];
#ifdef PACHIRI_SSE2
                __m128 sum = _mm_add_ps(_mm_add_ps(_mm_load_ps(r), _mm_load_ps(g)), _mm_load_ps(b));
                sum = _mm_min_ps(_mm_max_ps(sum, _mm_setzero_ps()), _mm_set1_ps((float)kSteps));
                const __m128i at = _mm_cvtps_epi32(sum);
                q[ri] = coded[_mm_extract_epi16(at, 0)];
                q[1] = coded[_mm_extract_epi16(at, 2)];
                q[bi] = coded[_mm_extract_epi16(at, 4)];
#else
                auto code = [&](int k) { return coded[(size_t)(std::clamp(r[k] + g[k] + b[k], 0.0f, (float)kSteps) + 0.5f)]; };
                const uint8_t red = code(0), green = code(1), blue = code(2);
                q[ri] = red;
                q[1] = green;
                q[bi] = blue;
#endif
            }
        });
    }
private:
    static constexpr int kSteps = 8192;
    static const uint8_t* Coded() {
        static const std::vector<uint8_t> table = [] {
            std::vector<uint8_t> t(kSteps + 1);
            for (int i = 0; i <= kSteps; ++i) t[(size_t)i] = (uint8_t)std::lround(255.0f * LinearToSrgb((float)i / kSteps));
            return t;
        }();
        return table.data();
    }
    alignas(16) float add_[3][256][4];
};

// Shown as they are, the colors of Adobe RGB look dull
inline void AdobeToSrgb(uint8_t* px, int w, int h, bool bgr) {
    static const RgbToSrgb adobe = [] {
        float light[3][256];
        for (int i = 0; i < 256; ++i) light[0][i] = light[1][i] = light[2][i] = std::pow((float)i / 255.0f, 563.0f / 256.0f);
        return RgbToSrgb(light, { 1.39835574f, -0.39835574f, 0, 0, 1, 0, 0, -0.04293288f, 1.04293288f });
    }();
    adobe.Convert(px, w, h, bgr);
}

} // namespace pachiri
