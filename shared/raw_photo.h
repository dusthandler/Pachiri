#pragma once

// RAW photos (CR2, CR3, NEF, ARW, RAF, DNG...), with LibRaw. The same code for Windows and Linux.
//
// Almost every RAW carries a JPEG made by the camera. That is what Pachiri shows, so a RAW opens as fast as any other
// photo and looks the way the camera shows it. The sensor's own data is developed only when that JPEG falls short
// (zooming past a small one) or there is none, and then it is given the look of the JPEG, so that the photo gains
// detail without changing color.
//
// LibRaw is a library apart, loaded with the first RAW: whoever has none never pays for it.

#include "raw_files.h"

#ifdef _WIN32
#define LIBRAW_NODLL // only the declarations are used: the functions are looked for once it is loaded
#endif
#include <libraw/libraw.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define PACHIRI_SSE2
#endif

#ifndef PACHIRI_RAW_TRACE
#define PACHIRI_RAW_TRACE(...) ((void)0) // the tests print here what is found in each photo
#endif

namespace pachiri_raw {

#ifdef _WIN32
using Path = std::wstring;
#else
using Path = std::string;
#endif

// ------------------------------------------------------------------------------------------------ the library
#define PACHIRI_RAW_COMMON(X) \
    X(libraw_init) X(libraw_close) X(libraw_versionNumber) X(libraw_unpack) X(libraw_unpack_thumb_ex) \
    X(libraw_dcraw_process) X(libraw_adjust_sizes_info_only) X(libraw_set_progress_handler) X(libraw_recycle_datastream) \
    X(libraw_set_dataerror_handler)
#ifdef _WIN32
#define PACHIRI_RAW_FUNCS(X) PACHIRI_RAW_COMMON(X) X(libraw_open_buffer)
#else
#define PACHIRI_RAW_FUNCS(X) PACHIRI_RAW_COMMON(X) X(libraw_open_file)
#endif

struct Library {
#define X(fn) decltype(&::fn) fn = nullptr;
    PACHIRI_RAW_FUNCS(X)
#undef X
    bool ok = false;

    // Loaded once, by whichever thread needs it first
    static const Library& Get() {
        static const Library lib;
        return lib;
    }

private:
    Library() {
#ifdef _WIN32
        // From Pachiri's own folder, and only from there
        std::vector<wchar_t> exe(32768);
        const DWORD n = GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size());
        std::wstring path(exe.data(), n < exe.size() ? n : 0);
        path = path.substr(0, path.find_last_of(L'\\') + 1) + L"raw\\libraw.dll";
        const HMODULE dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!dll) return;
#define X(fn) fn = reinterpret_cast<decltype(fn)>(reinterpret_cast<void*>(GetProcAddress(dll, #fn))); if (!fn) return;
#else
        const std::string name = "libraw_r.so." + std::to_string(LIBRAW_SHLIB_CURRENT);
        void* dll = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!dll) return;
#define X(fn) fn = reinterpret_cast<decltype(fn)>(dlsym(dll, #fn)); if (!fn) return;
#endif
        PACHIRI_RAW_FUNCS(X)
#undef X
        // The data is shared through structures: they must be the ones Pachiri was built with
        ok = (libraw_versionNumber() >> 8) == (LIBRAW_VERSION >> 8);
    }
};

// ------------------------------------------------------------------------------------------------ small helpers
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

// Position between two pixels, in 256 steps, -> weights of the 4 pixels around (Catmull-Rom: it keeps the edges sharp)
struct Weights {
    int16_t k[257][4]; // 16384 is one
    Weights() {
        for (int i = 0; i <= 256; ++i) {
            const float t = (float)i / 256.0f, t2 = t * t, t3 = t2 * t;
            k[i][0] = (int16_t)std::lround(8192.0f * (-t3 + 2 * t2 - t));
            k[i][1] = (int16_t)std::lround(8192.0f * (3 * t3 - 5 * t2 + 2));
            k[i][3] = (int16_t)std::lround(8192.0f * (t3 - t2));
            k[i][2] = (int16_t)(16384 - k[i][0] - k[i][1] - k[i][3]);
        }
    }
};

// The four values of a pixel at once. Every 64-bit PC has SSE2; the plain version is for the other processors
struct Pixel {
#ifdef PACHIRI_SSE2
    __m128 v;
    static Pixel At(const uint16_t* px) {
        return { _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(px)), _mm_setzero_si128())) };
    }
    // Between 4 x 4 pixels, of which `px` is the first
    static Pixel Between(const uint16_t (*px)[4], size_t stride, const int16_t* kx, const int16_t* ky) {
        __m128 sum = _mm_setzero_ps();
        for (int j = 0; j < 4; ++j, px += stride) {
            __m128 row = _mm_mul_ps(At(px[0]).v, _mm_set1_ps((float)kx[0]));
            for (int i = 1; i < 4; ++i) row = _mm_add_ps(row, _mm_mul_ps(At(px[i]).v, _mm_set1_ps((float)kx[i])));
            sum = _mm_add_ps(sum, _mm_mul_ps(row, _mm_set1_ps((float)ky[j])));
        }
        return { _mm_mul_ps(sum, _mm_set1_ps(1.0f / (16384.0f * 16384.0f))) };
    }
    // Its colors mixed: `m` has the three columns of the matrix, of 4 values each
    void Mix(const float* m, float gain, int* out) const {
        __m128 s = _mm_mul_ps(_mm_shuffle_ps(v, v, 0x00), _mm_loadu_ps(m));
        s = _mm_add_ps(s, _mm_mul_ps(_mm_shuffle_ps(v, v, 0x55), _mm_loadu_ps(m + 4)));
        s = _mm_add_ps(s, _mm_mul_ps(_mm_shuffle_ps(v, v, 0xAA), _mm_loadu_ps(m + 8)));
        s = _mm_min_ps(_mm_max_ps(_mm_mul_ps(s, _mm_set1_ps(gain)), _mm_setzero_ps()), _mm_set1_ps(65535.0f));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_cvttps_epi32(s));
    }
#else
    float v[4];
    static Pixel At(const uint16_t* px) { return { { (float)px[0], (float)px[1], (float)px[2], 0 } }; }
    static Pixel Between(const uint16_t (*px)[4], size_t stride, const int16_t* kx, const int16_t* ky) {
        Pixel p{ { 0, 0, 0, 0 } };
        for (int j = 0; j < 4; ++j, px += stride) {
            for (int i = 0; i < 4; ++i) for (int c = 0; c < 3; ++c) p.v[c] += (float)px[i][c] * (float)kx[i] * (float)ky[j] / (16384.0f * 16384.0f);
        }
        return p;
    }
    void Mix(const float* m, float gain, int* out) const {
        for (int c = 0; c < 3; ++c) out[c] = (int)std::clamp((v[0] * m[c] + v[1] * m[4 + c] + v[2] * m[8 + c]) * gain, 0.0f, 65535.0f);
    }
#endif
};

struct JpegSize { int w = 0, h = 0; };

// Size of a JPEG, from its frame header
inline JpegSize ReadJpegSize(const uint8_t* d, size_t n) {
    JpegSize s;
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return s;
    size_t p = 2;
    while (p + 9 < n) {
        if (d[p] != 0xFF) return s;
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            s.h = (d[p + 5] << 8) | d[p + 6];
            s.w = (d[p + 7] << 8) | d[p + 8];
            return s;
        }
        if (m == 0xDA || m == 0xD9) return s;
        p += 2 + (((size_t)d[p + 2] << 8) | d[p + 3]);
    }
    return s;
}

// The JPEG carries a color profile: whoever knows how to use it does not have to guess
inline bool HasColorProfile(const uint8_t* d, size_t n) {
    for (size_t p = 2; p + 18 < n && d[p] == 0xFF && d[p + 1] != 0xDA;) {
        if (d[p + 1] == 0xE2 && !memcmp(d + p + 4, "ICC_PROFILE", 11)) return true;
        p += d[p + 1] == 0xFF ? 1 : 2 + (((size_t)d[p + 2] << 8) | d[p + 3]);
    }
    return false;
}

// ------------------------------------------------------------------------------------------------ the look of the JPEG
// The camera's JPEG at a small size, 4 bytes per pixel, as it is stored (not turned)
struct Look {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    bool bgr = false;
    bool srgb = false; // its colors have already been converted, with its own profile
};

struct Rect { int x = 0, y = 0, w = 0, h = 0; };

// What takes the developed photo to the picture the camera made of it: color (a 3x3 matrix on the linear values and a
// curve per channel), light towards the corners, and shape, because cameras straighten what the lens bends.
struct Match {
    float m[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    std::vector<uint8_t> curve[3];                  // 65536 entries: linear value -> sRGB byte
    float light[2] = { 0, 0 };                      // gain = exp(light[0] * r^2 + light[1] * r^4)
    float bend[3] = { 0, 0, 0 };                    // source = position * (1 + bend[0] + bend[1] * r^2 + bend[2] * r^4) + shift
    float shift[2] = { 0, 0 };
    bool bent = false;
    // Positions go from the center, and 1 is the distance to the corner

    float Gain(float r2) const { return std::exp(r2 * (light[0] + light[1] * r2)); }
    void Source(float& x, float& y) const {
        const float r2 = x * x + y * y, k = 1.0f + bend[0] + r2 * (bend[1] + bend[2] * r2);
        x = x * k + shift[0];
        y = y * k + shift[1];
    }
};

namespace detail {

// Linear value (0..1) -> gamma-coded one, from a table
inline float Coded(float v) {
    static const std::vector<float> table = [] {
        std::vector<float> t(65536);
        for (int i = 0; i < 65536; ++i) t[(size_t)i] = LinearToSrgb((float)i / 65535.0f);
        return t;
    }();
    return table[(size_t)(std::clamp(v, 0.0f, 1.0f) * 65535.0f)];
}

// How many values are below each one, in 4096 steps
class Distribution {
public:
    Distribution() : count_(kBins + 1, 0) {}
    void Add(float v) {
        count_[(size_t)std::clamp((int)(v * kBins), 0, kBins)]++;
        ++total_;
    }
    // For n fractions evenly spaced, the value that has that fraction of the samples below
    std::vector<float> Quantiles(int n) const {
        std::vector<float> out((size_t)n);
        double before = 0;
        int bin = 0;
        for (int i = 0; i < n; ++i) {
            const double want = (i + 0.5) / n * total_;
            while (bin < kBins && before + count_[(size_t)bin] < want) before += count_[(size_t)bin++];
            const double inside = count_[(size_t)bin] ? (want - before) / count_[(size_t)bin] : 0.0;
            out[(size_t)i] = (float)((bin + inside) / kBins);
        }
        return out;
    }
private:
    static constexpr int kBins = 4096;
    std::vector<uint32_t> count_;
    double total_ = 0;
};

// Increasing curve from (0, 0) to (1, 1) through the points where two distributions have as many values below
struct Curve {
    std::vector<float> x, y;
    Curve(const Distribution& from, const Distribution& to) {
        const std::vector<float> a = from.Quantiles(128), b = to.Quantiles(128);
        x.push_back(0); y.push_back(0);
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i] <= x.back() + 1e-4f || a[i] >= 1.0f) continue;
            x.push_back(a[i]);
            y.push_back((std::max)(y.back(), (std::min)(b[i], 1.0f)));
        }
        x.push_back(1); y.push_back(1);
    }
    static float Along(const std::vector<float>& a, const std::vector<float>& b, float v) {
        const size_t i = (size_t)(std::upper_bound(a.begin(), a.end(), v) - a.begin());
        if (i == 0) return b.front();
        if (i >= a.size()) return b.back();
        const float d = a[i] - a[i - 1];
        return d <= 0 ? b[i] : b[i - 1] + (b[i] - b[i - 1]) * (v - a[i - 1]) / d;
    }
    float At(float v) const { return Along(x, y, v); }
    float Inverse(float v) const { return Along(y, x, v); }
};

// Solves a * x = b for a small symmetric system. False if it has no single solution
template <int N>
inline bool Solve(double (&a)[N][N], double (&b)[N]) {
    for (int i = 0; i < N; ++i) {
        int top = i;
        for (int r = i + 1; r < N; ++r) if (std::fabs(a[r][i]) > std::fabs(a[top][i])) top = r;
        if (std::fabs(a[top][i]) < 1e-30) return false;
        std::swap(a[i], a[top]);
        std::swap(b[i], b[top]);
        for (int r = 0; r < N; ++r) {
            if (r == i) continue;
            const double f = a[r][i] / a[i][i];
            for (int c = i; c < N; ++c) a[r][c] -= f * a[i][c];
            b[r] -= f * b[i];
        }
    }
    for (int i = 0; i < N; ++i) b[i] /= a[i][i];
    return true;
}

// Compares the developed photo with the camera's JPEG, both at the size of the small JPEG
class Matcher {
public:
    // `photo` is linear sRGB of 16 bits (4 values per pixel, rows of `stride`) and `area` the part that the JPEG shows
    Matcher(const uint16_t (*photo)[4], int stride, int rows, const Rect& area, const Look& look)
        : photo_(photo), stride_(stride), rows_(rows), area_(area), w_(look.w), h_(look.h), n_((size_t)look.w * look.h),
          half_(0.5f * std::hypot((float)look.w, (float)look.h)), jpeg_(n_ * 3), mine_(n_ * 3) {
        float linear[256];
        for (int i = 0; i < 256; ++i) linear[i] = SrgbToLinear((float)i / 255.0f);
        for (size_t i = 0; i < n_; ++i) for (int c = 0; c < 3; ++c) jpeg_[i * 3 + c] = linear[look.px[i * 4 + (look.bgr ? 2 - c : c)]];
    }

    // False when they have nothing to do with each other: the data is damaged
    bool Run(Match& out) {
        if (w_ < 16 || h_ < 16 || area_.w < w_ || area_.h < h_) return false;
        Sample(out);
        FindColor(out);
        if (w_ >= 300 && FindShape(out)) {
            Sample(out);
            FindColor(out);
        }
        return FinishColor(out);
    }

private:
    static constexpr int kEvery = 2; // one of every four pixels is enough to find the color

    static float Luma(const float* v) { return 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2]; }
    static float Mix(const Match& m, const float* v, int c) { return (std::max)(0.0f, m.m[c * 3] * v[0] + m.m[c * 3 + 1] * v[1] + m.m[c * 3 + 2] * v[2]); }
    float Radius2(int x, int y) const {
        const float dx = ((float)x + 0.5f - 0.5f * (float)w_) / half_, dy = ((float)y + 0.5f - 0.5f * (float)h_) / half_;
        return dx * dx + dy * dy;
    }

    // The developed photo reduced to the size of the small JPEG, with the shape found so far
    void Sample(const Match& m) {
        const float scale = (float)area_.w / (float)w_, vscale = (float)area_.h / (float)h_;
        const float half = 0.5f * std::hypot((float)area_.w, (float)area_.h);
        const int side = (std::max)(1, (int)scale), step = (std::max)(1, side / 4);
        ParallelRows(h_, [&](int from, int to) {
            for (int y = from; y < to; ++y) {
                for (int x = 0; x < w_; ++x) {
                    float cx = ((float)x + 0.5f) * scale, cy = ((float)y + 0.5f) * vscale;
                    if (m.bent) {
                        cx = (cx - 0.5f * (float)area_.w) / half;
                        cy = (cy - 0.5f * (float)area_.h) / half;
                        m.Source(cx, cy);
                        cx = cx * half + 0.5f * (float)area_.w;
                        cy = cy * half + 0.5f * (float)area_.h;
                    }
                    const int x0 = area_.x + (int)std::lround(cx - 0.5f * (float)side), y0 = area_.y + (int)std::lround(cy - 0.5f * (float)side);
                    uint32_t sum[3] = { 0, 0, 0 }, count = 0;
                    for (int v = y0; v < y0 + side; v += step) {
                        const size_t row = (size_t)std::clamp(v, 0, rows_ - 1) * (size_t)stride_;
                        for (int u = x0; u < x0 + side; u += step, ++count) {
                            const uint16_t* q = photo_[row + (size_t)std::clamp(u, 0, stride_ - 1)];
                            for (int c = 0; c < 3; ++c) sum[c] += q[c];
                        }
                    }
                    float* o = &mine_[((size_t)y * w_ + x) * 3];
                    for (int c = 0; c < 3; ++c) o[c] = (float)sum[c] / ((float)count * 65535.0f);
                }
            }
        });
    }

    // The JPEG is the photo with its colors mixed (matrix), its corners brightened and then a tone curve on top.
    // Each one is found from the others
    void FindColor(Match& out) const {
        for (int round = 0; round < 4; ++round) {
            Distribution from, to;
            for (int y = 0; y < h_; y += kEvery) {
                for (int x = 0; x < w_; x += kEvery) {
                    const size_t k = ((size_t)y * w_ + x) * 3;
                    const float v[3] = { Mix(out, &mine_[k], 0), Mix(out, &mine_[k], 1), Mix(out, &mine_[k], 2) };
                    from.Add(Coded(Luma(v) * out.Gain(Radius2(x, y))));
                    to.Add(Coded(Luma(&jpeg_[k])));
                }
            }
            const Curve tone(from, to);
            float undo[1024]; // the JPEG's values before that curve
            for (int i = 0; i < 1024; ++i) undo[i] = SrgbToLinear(tone.Inverse((float)i / 1023.0f));

            double a[3][3] = {}, b[3][3] = {}, power = 0, la[2][2] = {}, lb[2] = {}, lit = 0;
            for (int y = 0; y < h_; y += kEvery) {
                for (int x = 0; x < w_; x += kEvery) {
                    const size_t k = ((size_t)y * w_ + x) * 3;
                    const float r2 = Radius2(x, y), gain = out.Gain(r2);
                    const float v[3] = { mine_[k] * gain, mine_[k + 1] * gain, mine_[k + 2] * gain };
                    float q[3], top = 0, low = 1;
                    for (int c = 0; c < 3; ++c) {
                        const float coded = Coded(jpeg_[k + c]);
                        q[c] = undo[(int)(coded * 1023.0f)];
                        top = (std::max)(top, (std::max)(coded, mine_[k + c]));
                        low = (std::min)(low, coded);
                    }
                    if (top > 0.95f || low < 0.02f) continue; // burnt or black: there is nothing left to learn from
                    const float g[3] = { Mix(out, v, 0), Mix(out, v, 1), Mix(out, v, 2) };
                    const float level = Luma(g) + 0.01f, off = (std::fabs(g[0] - q[0]) + std::fabs(g[1] - q[1]) + std::fabs(g[2] - q[2])) / level;
                    const double weight = 1.0 / (level * level * (1.0 + 20.0 * off)); // what does not fit counts little
                    for (int i = 0; i < 3; ++i) {
                        for (int j = 0; j < 3; ++j) { a[i][j] += weight * v[i] * v[j]; b[i][j] += weight * q[i] * v[j]; }
                        power += weight * v[i] * v[i];
                    }
                    // Light left towards the corners
                    const double e = std::log((Luma(q) + 0.002f) / (Luma(g) + 0.002f)), w2 = 1.0 / (1.0 + 20.0 * e * e), t[2] = { r2 - 0.33, r2 * r2 - 0.17 };
                    for (int i = 0; i < 2; ++i) { for (int j = 0; j < 2; ++j) la[i][j] += w2 * t[i] * t[j]; lb[i] += w2 * t[i] * e; }
                    lit += w2;
                }
            }
            if (power <= 0) return;
            // A photo of few colors says little about how they mix: pull gently towards leaving them alone, and
            // towards grey staying grey
            const double pull = power * 0.002, grey = power * 0.05 / 9;
            for (int c = 0; c < 3; ++c) {
                double s[3][3], t[3];
                for (int i = 0; i < 3; ++i) {
                    for (int j = 0; j < 3; ++j) s[i][j] = a[i][j] + grey + (i == j ? pull : 0);
                    t[i] = b[c][i] + grey + (i == c ? pull : 0);
                }
                if (Solve(s, t)) for (int j = 0; j < 3; ++j) out.m[c * 3 + j] = (float)t[j];
            }
            la[0][0] += lit * 0.002;
            la[1][1] += lit * 0.002;
            if (Solve(la, lb)) {
                // Cameras only brighten the corners, and never more than three stops
                const double l0 = std::clamp(out.light[0] + lb[0], 0.0, 2.0), l1 = std::clamp(out.light[1] + lb[1], -l0 * 0.5, 2.0 - l0);
                out.light[0] = (float)l0;
                out.light[1] = (float)l1;
            }
        }
    }

    // What the common curve does not explain (warm shadows, cold lights) goes in a curve per channel
    bool FinishColor(Match& out) const {
        double off = 0;
        for (int c = 0; c < 3; ++c) {
            Distribution from, to;
            for (int y = 0; y < h_; y += kEvery) {
                for (int x = 0; x < w_; x += kEvery) {
                    const size_t k = ((size_t)y * w_ + x) * 3;
                    from.Add(Coded(Mix(out, &mine_[k], c) * out.Gain(Radius2(x, y))));
                    to.Add(Coded(jpeg_[k + c]));
                }
            }
            const Curve curve(from, to);
            out.curve[c].resize(65536);
            for (int i = 0; i < 65536; ++i) out.curve[c][(size_t)i] = (uint8_t)std::lround(255.0f * curve.At(Coded((float)i / 65535.0f)));
            for (int y = 0; y < h_; y += 3) {
                for (int x = 0; x < w_; x += 3) {
                    const size_t k = ((size_t)y * w_ + x) * 3;
                    const float v = (std::min)(1.0f, Mix(out, &mine_[k], c) * out.Gain(Radius2(x, y)));
                    off += std::fabs((double)out.curve[c][(size_t)(v * 65535.0f)] - 255.0 * Coded(jpeg_[k + c]));
                }
            }
        }
        off /= 3.0 * ((h_ + 2) / 3) * ((w_ + 2) / 3);
        PACHIRI_RAW_TRACE("[diferencia %.1f; luz %.2f %.2f; matriz %.2f %.2f %.2f / %.2f %.2f %.2f / %.2f %.2f %.2f] ", off, out.light[0], out.light[1],
                          out.m[0], out.m[1], out.m[2], out.m[3], out.m[4], out.m[5], out.m[6], out.m[7], out.m[8]);
        return off < 30.0;
    }

    // Follows small pieces of the JPEG to where they are in the developed photo, and from there how the camera bent it
    bool FindShape(Match& out) const {
        std::vector<float> a(n_), b(n_); // brightness of the JPEG and of the photo with its colors
        for (int y = 0; y < h_; ++y) {
            for (int x = 0; x < w_; ++x) {
                const size_t i = (size_t)y * w_ + x;
                const float v[3] = { Mix(out, &mine_[i * 3], 0), Mix(out, &mine_[i * 3], 1), Mix(out, &mine_[i * 3], 2) };
                a[i] = Coded(Luma(&jpeg_[i * 3]));
                b[i] = Coded(Luma(v) * out.Gain(Radius2(x, y)));
            }
        }
        const int sw = w_ / 4, sh = h_ / 4;
        const std::vector<float> sa = Quarter(a), sb = Quarter(b);

        struct Pair { float x, y, dx, dy; double weight; };
        std::vector<Pair> pairs;
        const int radius = 14, gap = 30;
        for (int y = radius + 2; y < h_ - radius - 2; y += gap) {
            for (int x = radius + 2; x < w_ - radius - 2; x += gap) {
                if (!Textured(a, x, y, radius)) continue;
                // First at a quarter of the size, far and wide, and then at full size around what was found
                float dx = 0, dy = 0;
                if (Find(sa, sb, sw, sh, x / 4, y / 4, 5, 0, 0, 6, dx, dy) < 0.6f) continue;
                if (Find(a, b, w_, h_, x, y, radius, (int)std::lround(dx * 4), (int)std::lround(dy * 4), 4, dx, dy) < 0.8f) continue;
                pairs.push_back({ ((float)x + 0.5f - 0.5f * (float)w_) / half_, ((float)y + 0.5f - 0.5f * (float)h_) / half_, dx / half_, dy / half_, 1.0 });
            }
        }
        PACHIRI_RAW_TRACE("[piezas %zu] ", pairs.size());
        if (pairs.size() < 12) return false;

        // Displacement = position * (bend0 + bend1 * r^2 + bend2 * r^4) + shift, leaving out the pieces that got lost
        double p[5] = {};
        const double unit = 1.0 / half_; // one pixel of the small JPEG
        for (int round = 0; round < 12; ++round) {
            double m[5][5] = {}, v[5] = {};
            for (Pair& q : pairs) {
                const double r2 = (double)q.x * q.x + (double)q.y * q.y;
                for (int axis = 0; axis < 2; ++axis) {
                    const double at = axis ? q.y : q.x, d = axis ? q.dy : q.dx;
                    const double row[5] = { at, at * r2, at * r2 * r2, axis ? 0.0 : 1.0, axis ? 1.0 : 0.0 };
                    for (int i = 0; i < 5; ++i) { for (int j = 0; j < 5; ++j) m[i][j] += q.weight * row[i] * row[j]; v[i] += q.weight * row[i] * d; }
                }
            }
            // With little to go by, better straight than wrong
            const double prior[5] = { 0.03, 0.05, 0.05, 0.01, 0.01 };
            for (int i = 0; i < 5; ++i) m[i][i] += unit * unit * 0.25 / (prior[i] * prior[i]);
            if (!Solve(m, v)) return false;
            std::copy(v, v + 5, p);
            for (Pair& q : pairs) {
                const double r2 = (double)q.x * q.x + (double)q.y * q.y, k = p[0] + r2 * (p[1] + p[2] * r2);
                const double ex = (q.x * k + p[3] - q.dx) / unit, ey = (q.y * k + p[4] - q.dy) / unit, scale = round < 4 ? 1.5 : 0.4;
                q.weight = 1.0 / (1.0 + (ex * ex + ey * ey) / (scale * scale));
            }
        }
        size_t agree = 0;
        for (const Pair& q : pairs) if (q.weight > 0.3) ++agree;
        PACHIRI_RAW_TRACE("[de acuerdo %zu: %.4f %.4f %.4f; %.4f %.4f] ", agree, p[0], p[1], p[2], p[3], p[4]);
        if (agree < 10 || agree * 2 < pairs.size()) return false;
        // How far it moves things. Nothing the eye can see: the pixels are left where they are
        double most = 0;
        for (double r = 0; r <= 1.0; r += 0.05) {
            const double k = p[0] + r * r * (p[1] + p[2] * r * r);
            most = (std::max)(most, std::fabs(r * k) + std::hypot(p[3], p[4]));
            if (std::fabs(k) > 0.15) return false; // no lens does this
        }
        if (most < 0.35 * unit) return false;
        for (int i = 0; i < 3; ++i) out.bend[i] = (float)p[i];
        out.shift[0] = (float)p[3];
        out.shift[1] = (float)p[4];
        out.bent = true;
        return true;
    }

    std::vector<float> Quarter(const std::vector<float>& v) const {
        const int sw = w_ / 4, sh = h_ / 4;
        std::vector<float> o((size_t)sw * sh);
        for (int y = 0; y < sh; ++y) {
            for (int x = 0; x < sw; ++x) {
                float s = 0;
                for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) s += v[(size_t)(y * 4 + j) * w_ + x * 4 + i];
                o[(size_t)y * sw + x] = s / 16.0f;
            }
        }
        return o;
    }

    // Has detail in both directions: a line could slide along itself without noticing
    bool Textured(const std::vector<float>& v, int x, int y, int r) const {
        double xx = 0, yy = 0, xy = 0;
        for (int j = -r; j < r; ++j) {
            for (int i = -r; i < r; ++i) {
                const size_t k = (size_t)(y + j) * w_ + x + i;
                const double gx = v[k + 1] - v[k], gy = v[k + (size_t)w_] - v[k];
                xx += gx * gx; yy += gy * gy; xy += gx * gy;
            }
        }
        const double least = 0.5 * (xx + yy - std::sqrt((xx - yy) * (xx - yy) + 4 * xy * xy));
        return least / (4.0 * r * r) > 0.00005;
    }

    // Best place in b for the piece of a around (x, y), looking `reach` pixels around (ox, oy). Returns how alike (0..1)
    static float Find(const std::vector<float>& a, const std::vector<float>& b, int w, int h, int x, int y, int r, int ox, int oy,
                      int reach, float& dx, float& dy) {
        x = std::clamp(x, r, w - 1 - r);
        y = std::clamp(y, r, h - 1 - r);
        const int size = 2 * reach + 1, count = (2 * r + 1) * (2 * r + 1);
        std::vector<float> score((size_t)size * size, -1.0f);
        double ma = 0, va = 0;
        for (int j = -r; j <= r; ++j) for (int i = -r; i <= r; ++i) { const double v = a[(size_t)(y + j) * w + x + i]; ma += v; va += v * v; }
        ma /= count;
        va = va / count - ma * ma;
        int best = -1;
        for (int t = 0; t < size * size; ++t) {
            const int u = x + ox + t % size - reach, v = y + oy + t / size - reach;
            if (u < r || v < r || u >= w - r || v >= h - r) continue;
            double mb = 0, vb = 0, ab = 0;
            for (int j = -r; j <= r; ++j) {
                const float *pa = &a[(size_t)(y + j) * w + x - r], *pb = &b[(size_t)(v + j) * w + u - r];
                float sb = 0, sbb = 0, sab = 0;
                for (int i = 0; i <= 2 * r; ++i) { sb += pb[i]; sbb += pb[i] * pb[i]; sab += pa[i] * pb[i]; }
                mb += sb; vb += sbb; ab += sab;
            }
            mb /= count;
            vb = vb / count - mb * mb;
            if (va > 1e-9 && vb > 1e-9) score[(size_t)t] = (float)((ab / count - ma * mb) / std::sqrt(va * vb));
            if (best < 0 || score[(size_t)t] > score[(size_t)best]) best = t;
        }
        if (best < 0) return 0;
        const int bx = best % size, by = best / size;
        dx = (float)(ox + bx - reach);
        dy = (float)(oy + by - reach);
        if (bx == 0 || by == 0 || bx == size - 1 || by == size - 1) return 0; // it may go on outside
        auto peak = [](float l, float c, float n) { const float d = l - 2 * c + n; return d < -1e-6f ? std::clamp(0.5f * (l - n) / d, -0.5f, 0.5f) : 0.0f; };
        const float c = score[(size_t)best];
        dx += peak(score[(size_t)best - 1], c, score[(size_t)best + 1]);
        dy += peak(score[(size_t)(best - size)], c, score[(size_t)(best + size)]);
        return c;
    }

    const uint16_t (*photo_)[4];
    int stride_, rows_;
    Rect area_;
    int w_, h_;
    size_t n_;
    float half_;
    std::vector<float> jpeg_, mine_; // linear, 3 values per pixel
};

} // namespace detail

// Cameras can save their JPEG in Adobe RGB without saying so inside it. Shown as it is, it looks dull
inline void AdobeToSrgb(uint8_t* px, int w, int h, bool bgr) {
    static const std::vector<float> linear = [] {
        std::vector<float> t(256);
        for (int i = 0; i < 256; ++i) t[(size_t)i] = std::pow((float)i / 255.0f, 563.0f / 256.0f);
        return t;
    }();
    static const std::vector<uint8_t> coded = [] {
        std::vector<uint8_t> t(4097);
        for (int i = 0; i <= 4096; ++i) t[(size_t)i] = (uint8_t)std::lround(255.0f * LinearToSrgb((float)i / 4096.0f));
        return t;
    }();
    const int ri = bgr ? 2 : 0, bi = bgr ? 0 : 2;
    ParallelRows(h, [&](int from, int to) {
        for (uint8_t *q = px + (size_t)from * w * 4, *end = px + (size_t)to * w * 4; q != end; q += 4) {
            const float r = linear[q[ri]], g = linear[q[1]], b = linear[q[bi]];
            auto code = [](float v) { return coded[(size_t)(std::clamp(v, 0.0f, 1.0f) * 4096.0f + 0.5f)]; };
            q[ri] = code(1.39835574f * r - 0.39835574f * g);
            q[1] = code(g);
            q[bi] = code(1.04293288f * b - 0.04293288f * g);
        }
    });
}

// ------------------------------------------------------------------------------------------------ one RAW file
class Photo {
public:
    struct Preview {
        const uint8_t* data = nullptr; // valid until another preview is asked for
        size_t size = 0;
        int w = 0, h = 0;              // as stored, before turning it
        int orientation = 1;           // EXIF orientation it has to be shown with (what the JPEG itself says does not count)
        bool adobeRgb = false;
    };
    // Decodes a JPEG as it is stored, reduced so that its longest side has at least `side` pixels
    using DecodeSmall = std::function<bool(const uint8_t* data, size_t size, int side, Look& out)>;
    // Returns room for w x h pixels of 4 bytes
    using Allocate = std::function<uint8_t*(int w, int h)>;

    explicit Photo(DecodeSmall decode) : decode_(std::move(decode)) {}
    Photo(const Photo&) = delete;
    Photo& operator=(const Photo&) = delete;
    ~Photo() { Close(); }

    // False if LibRaw is missing or does not know the file
    bool Open(const Path& path) {
        Close();
        const Library& lib = Library::Get();
        if (!lib.ok) return false;
        raw_ = lib.libraw_init(0);
        if (!raw_) return false;
        lib.libraw_set_dataerror_handler(raw_, [](void* self, const char*, INT64) { static_cast<Photo*>(self)->damaged_ = true; }, this);
        if (!OpenFile(path) || Identify(raw_) != LIBRAW_SUCCESS) { Close(); return false; }
        ReadGeometry();
        ReadInfo();
        return width_ > 0 && height_ > 0;
    }

    void Close() {
        if (raw_ && !broken_) Library::Get().libraw_close(raw_);
        raw_ = nullptr;
        broken_ = damaged_ = false;
        previews_.clear();
        CloseFile();
    }

    // Size of the photo as it is seen: without the margins of the sensor, and upright
    int Width() const { return Turned(orientation_) ? height_ : width_; }
    int Height() const { return Turned(orientation_) ? width_ : height_; }
    const Info& Data() const { return info_; }
    // The JPEG inside has every pixel of the photo: there is nothing to gain by developing it
    bool PreviewIsFull() const { return full_; }
    // There is a JPEG good enough to be the photo. The 160x120 of the oldest cameras is only a thumbnail
    bool HasPreview() const { return main_.w >= kSmallest; }
    // Its size, upright. 0 if there is none
    int PreviewWidth() const { return Turned(main_.orientation) ? main_.h : main_.w; }
    int PreviewHeight() const { return Turned(main_.orientation) ? main_.w : main_.h; }

    // The smallest JPEG inside with at least w x h pixels once upright, or the biggest one if none has them
    bool GetPreview(int w, int h, Preview& out) {
        auto enough = [&](const Stored& p) { return (Turned(p.orientation) ? p.h : p.w) >= w && (Turned(p.orientation) ? p.w : p.h) >= h; };
        // They go from big to small: the ones that are enough from the end, and then the others. The first that is well
        for (size_t i = previews_.size(); i-- > 0;) if (enough(previews_[i]) && Load(previews_[i].index, previews_[i].orientation, out)) return true;
        for (const Stored& p : previews_) if (!enough(p) && Load(p.index, p.orientation, out)) return true;
        return false;
    }

    // Develops the photo: `half` gives half its width and height, several times faster. The result is 8-bit sRGB,
    // upright. Afterwards the file is closed: there are no more previews. False if the data is damaged and the JPEG is
    // a better picture of the photo, if there is no memory for it, or if `cancel` asked for it.
    bool Develop(bool half, bool bgr, const Allocate& allocate, const std::atomic<bool>* cancel = nullptr) {
        if (!raw_ || broken_) return false;
        const Library& lib = Library::Get();
        Look look;
        const bool hasLook = GetLook(look);

        const int sensorWidth = raw_->sizes.width;
        libraw_output_params_t& o = raw_->params;
        o.half_size = half ? 1 : 0;
        o.use_camera_wb = 1;
        o.output_color = 1; // sRGB
        o.no_auto_bright = 1;
        // AHD, or the quicker PPG when there are so many pixels that nobody could tell. For the X-Trans sensors of
        // Fujifilm, 2 means one pass instead of three: half the time and no visible difference
        o.user_qual = raw_->idata.filters == LIBRAW_XTRANS || (int64_t)width_ * height_ > 30000000 ? 2 : 3;
        if (cancel) lib.libraw_set_progress_handler(raw_, [](void* c, enum LibRaw_progress, int, int) {
            return static_cast<const std::atomic<bool>*>(c)->load() ? 1 : 0;
        }, const_cast<std::atomic<bool>*>(cancel));
        if (Guarded([&] { return lib.libraw_unpack(raw_); }) != LIBRAW_SUCCESS) return false;
        if (damaged_ && HasPreview()) return false;
        lib.libraw_recycle_datastream(raw_); // whoever wants to move or delete the file can do it now
        CloseFile();
        if (lib.libraw_dcraw_process(raw_) != LIBRAW_SUCCESS || !raw_->image) return false;
        if (cancel && cancel->load()) return false;

        // The developed picture still has the margins. `visible_` says what part of it is the photo
        const int stride = raw_->sizes.width, rows = raw_->sizes.height;
        Rect area = visible_;
        if (special_) area = { 0, 0, stride, rows };
        else if (stride < sensorWidth * 3 / 4) area = { area.x / 2, area.y / 2, area.w / 2, area.h / 2 }; // not all can be halved
        area.w = (std::min)(area.w, stride - area.x);
        area.h = (std::min)(area.h, rows - area.y);
        if (area.w < 1 || area.h < 1) return false;
        uint16_t (*img)[4] = raw_->image;
        if (raw_->idata.colors == 1) for (size_t i = 0, n = (size_t)stride * rows; i < n; ++i) img[i][1] = img[i][2] = img[i][0];

        Match match;
        if (hasLook) {
            if (!detail::Matcher(img, stride, rows, area, look).Run(match)) return false;
        } else {
            OwnLook(img, stride, area, match);
        }
        if (cancel && cancel->load()) return false;

        const bool turned = Turned(orientation_);
        const int w = turned ? area.h : area.w, h = turned ? area.w : area.h;
        uint8_t* out = allocate(w, h);
        if (!out) return false;
        Paint(img, stride, rows, area, match, bgr, out, w, h);
        return true;
    }

    static bool Turned(int orientation) { return orientation >= 5; } // its width is the height it is stored with

private:
    static constexpr int kSmallest = 480;  // width of the smallest JPEG worth showing
    static constexpr int kLookSide = 512;
    struct Stored { int index = 0, w = 0, h = 0, orientation = 1; };

    // Something LibRaw reads can disappear in the middle (a memory card pulled out). With a file mapped in memory,
    // Windows tells it with an exception of the processor
    template <typename F>
    int Guarded(F&& f) {
#ifdef _MSC_VER
        __try { return f(); }
        __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            broken_ = true; // LibRaw was left halfway: it is not touched again
            return LIBRAW_IO_ERROR;
        }
#else
        return f();
#endif
    }

#ifdef _WIN32
    // Mapped in memory: only what is read is brought from the disk, and meanwhile other programs can still rename or
    // delete the file (LibRaw's own way of opening it does not let them)
    bool OpenFile(const Path& path) {
        file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER size{};
        if (file_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(file_, &size) || size.QuadPart < 64) return false;
        const HANDLE mapping = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) return false;
        view_ = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(mapping);
        size_ = (size_t)size.QuadPart;
        return view_ != nullptr;
    }
    int Identify(libraw_data_t* r) {
        return Guarded([&] { return Library::Get().libraw_open_buffer(r, view_, size_); });
    }
    size_t Peek(int64_t offset, uint8_t* out, size_t n) {
        if (offset < 0 || (uint64_t)offset >= size_) return 0;
        n = (std::min)(n, size_ - (size_t)offset);
        return Guarded([&] { memcpy(out, static_cast<const uint8_t*>(view_) + offset, n); return 0; }) == 0 ? n : 0;
    }
    void CloseFile() {
        if (view_) UnmapViewOfFile(view_);
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
        view_ = nullptr;
        file_ = INVALID_HANDLE_VALUE;
    }
    HANDLE file_ = INVALID_HANDLE_VALUE;
    void* view_ = nullptr;
    size_t size_ = 0;
#else
    bool OpenFile(const Path& path) { path_ = path; return true; }
    int Identify(libraw_data_t* r) { return Library::Get().libraw_open_file(r, path_.c_str()); }
    size_t Peek(int64_t offset, uint8_t* out, size_t n) {
        const int fd = open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return 0;
        const ssize_t got = pread(fd, out, n, (off_t)offset);
        close(fd);
        return got > 0 ? (size_t)got : 0;
    }
    void CloseFile() {}
    std::string path_;
#endif

    bool Load(int index, int orientation, Preview& out) {
        const Library& lib = Library::Get();
        if (Guarded([&] { return lib.libraw_unpack_thumb_ex(raw_, index); }) != LIBRAW_SUCCESS) return false;
        const libraw_thumbnail_t& t = raw_->thumbnail;
        if (t.tformat != LIBRAW_THUMBNAIL_JPEG || !t.thumb) return false;
        out.data = reinterpret_cast<const uint8_t*>(t.thumb);
        out.size = t.tlength;
        const JpegSize s = ReadJpegSize(out.data, out.size);
        out.w = s.w;
        out.h = s.h;
        out.orientation = orientation;
        out.adobeRgb = adobeRgb_;
        return s.w > 0 && s.h > 0;
    }

    // Sensors with the pixels in diagonal (old Fujis) or not square (old Nikons): LibRaw decides the final size
    bool SpecialSize(int& w, int& h) {
        const Library& lib = Library::Get();
        const float aspect = raw_->sizes.pixel_aspect;
        if (raw_->idata.maker_index == LIBRAW_CAMERAMAKER_Fujifilm && raw_->idata.filters > 1000) {
            // Asking for the size leaves LibRaw unable to develop: another copy is asked
            libraw_data_t* r = lib.libraw_init(0);
            if (!r) return false;
            bool changed = false;
            if (Identify(r) == LIBRAW_SUCCESS && lib.libraw_adjust_sizes_info_only(r) == LIBRAW_SUCCESS) {
                const bool swap = (raw_->sizes.flip & 4) != 0;
                const int fw = swap ? r->sizes.iheight : r->sizes.iwidth, fh = swap ? r->sizes.iwidth : r->sizes.iheight;
                changed = fw != w || fh != h;
                w = fw;
                h = fh;
            }
            if (!broken_) lib.libraw_close(r);
            return changed;
        }
        if (aspect > 0.2f && aspect < 0.995f) h = (int)((float)h / aspect + 0.5f);
        else if (aspect > 1.005f && aspect < 5.0f) w = (int)((float)w * aspect + 0.5f);
        else return false;
        return true;
    }

    static bool Alike(double a, double b, double margin) { return std::fabs(std::log(a / b)) < margin; }

    void ReadGeometry() {
        const libraw_image_sizes_t s = raw_->sizes;
        // LibRaw counts turns its own way: these are the EXIF orientations
        static const int kExif[8] = { 1, 2, 4, 3, 5, 8, 6, 7 };
        orientation_ = kExif[s.flip & 7];
        visible_ = { 0, 0, s.width, s.height };
        special_ = SpecialSize(visible_.w, visible_.h);
        if (!special_) {
            // The part of the sensor the camera uses for the photo
            const libraw_raw_inset_crop_t& c = s.raw_inset_crops[0];
            Rect crop = { (int)c.cleft - s.left_margin, (int)c.ctop - s.top_margin, c.cwidth, c.cheight };
            if (c.cleft == 0xFFFF || c.ctop == 0xFFFF) crop.x = (s.width - crop.w) / 2, crop.y = (s.height - crop.h) / 2;
            if (crop.x >= 0 && crop.y >= 0 && crop.w > s.width / 2 && crop.h > s.height / 2 &&
                crop.x + crop.w <= s.width && crop.y + crop.h <= s.height) visible_ = crop;
        }

        const int space = raw_->idata.dng_version ? raw_->color.dng_levels.preview_colorspace : 0;
        adobeRgb_ = space ? space == 3 : (raw_->color.ExifColorSpace == LIBRAW_COLORSPACE_AdobeRGB ||
                                          raw_->makernotes.common.ColorSpace == LIBRAW_COLORSPACE_AdobeRGB);

        // The JPEGs inside
        std::vector<Stored> found;
        for (int i = 0; i < raw_->thumbs_list.thumbcount && i < LIBRAW_THUMBNAIL_MAXCOUNT; ++i) {
            const libraw_thumbnail_item_t& t = raw_->thumbs_list.thumblist[i];
            if (t.tformat != LIBRAW_INTERNAL_THUMBNAIL_JPEG || t.tlength < 64) continue;
            if (t.twidth && (int64_t)t.tlength >= (int64_t)t.twidth * t.theight * 3) continue; // not a JPEG, although LibRaw says so
            Stored p{ i, t.twidth, t.theight, orientation_ };
            if (p.w <= 0 || p.h <= 0) { // Canon CR3: the size is only in the JPEG itself
                uint8_t start[2048];
                const JpegSize size = ReadJpegSize(start, Peek(t.toffset, start, sizeof(start)));
                Preview loaded;
                if (size.w <= 0 && !Load(i, orientation_, loaded)) continue;
                p.w = size.w > 0 ? size.w : loaded.w;
                p.h = size.w > 0 ? size.h : loaded.h;
            }
            found.push_back(p);
        }
        std::sort(found.begin(), found.end(), [](const Stored& a, const Stored& b) { return (int64_t)a.w * a.h > (int64_t)b.w * b.h; });

        // The biggest one says what shape the photo has: the camera may have been set to 16:9 or to square
        double shape = (double)visible_.w / visible_.h;
        main_ = barred_ = {};
        for (Stored p : found) {
            if (p.w < kSmallest) break;
            double seen = (double)p.w / p.h;
            if (Turned(orientation_) && !Alike(seen, shape, 0.15) && Alike(1.0 / seen, shape, 0.15)) {
                p.orientation = 1; // some cameras store it already upright
                seen = 1.0 / seen;
            }
            if (!Alike(seen, shape, 0.012)) {
                if (p.orientation != orientation_ || HasBars(p, shape)) { // black bars around the photo: not good to be shown
                    if (!barred_.w) barred_ = p;
                    continue;
                }
                if (!special_) {
                    Rect v = visible_;
                    if (seen > shape) v.h = (std::max)(1, (int)std::lround(v.w / seen));
                    else v.w = (std::max)(1, (int)std::lround(v.h * seen));
                    v.x += (visible_.w - v.w) / 2;
                    v.y += (visible_.h - v.h) / 2;
                    visible_ = v;
                }
                shape = seen;
            }
            main_ = p;
            break;
        }
        width_ = visible_.w;
        height_ = visible_.h;
        full_ = false;
        if (main_.w) {
            const bool upright = main_.orientation != orientation_;
            const int w = upright ? main_.h : main_.w, h = upright ? main_.w : main_.h;
            full_ = w >= visible_.w * 0.9;
            if (full_) { width_ = w; height_ = h; } // its pixels are the ones shown: its size is the size of the photo
        }
        // All the ones with that shape. The others are thumbnails with black bars
        for (Stored p : found) {
            const double seen = (double)p.w / p.h;
            if (Alike(seen, shape, 0.03)) previews_.push_back(p);
            else if (Turned(orientation_) && Alike(1.0 / seen, shape, 0.03)) { p.orientation = 1; previews_.push_back(p); }
            else if (!barred_.w) barred_ = p;
        }
    }

    // The photo is `shape` wide, and the JPEG fills what is left with black
    bool HasBars(const Stored& p, double shape) {
        Preview jpeg;
        Look l;
        if (!Load(p.index, p.orientation, jpeg) || !decode_(jpeg.data, jpeg.size, 160, l)) return true;
        const Rect in = Inside(l, shape);
        int brightest = 0;
        for (int y = 0; y < l.h; ++y) {
            for (int x = 0; x < l.w; ++x) {
                // Two pixels of margin: the edge of the photo spreads over the bar when it is compressed
                if (x >= in.x - 2 && x < in.x + in.w + 2 && y >= in.y - 2 && y < in.y + in.h + 2) continue;
                const uint8_t* q = &l.px[((size_t)y * l.w + x) * 4];
                brightest = (std::max)(brightest, (int)(std::max)({ q[0], q[1], q[2] }));
            }
        }
        return brightest < 40;
    }

    // The part of the image, centered, that has that shape
    static Rect Inside(const Look& l, double shape) {
        Rect r{ 0, 0, l.w, l.h };
        if ((double)l.w / l.h > shape) r.w = (std::max)(1, (int)std::lround(l.h * shape));
        else r.h = (std::max)(1, (int)std::lround(l.w / shape));
        r.x = (l.w - r.w) / 2;
        r.y = (l.h - r.h) / 2;
        return r;
    }

    // A small copy of the camera's JPEG, turned like the sensor's data: with it the developed photo gets its colors
    bool GetLook(Look& out) {
        Preview jpeg;
        const bool bars = previews_.empty();
        if (bars ? !barred_.w || !Load(barred_.index, barred_.orientation, jpeg) : !GetPreview(kLookSide, 1, jpeg)) return false;
        if (jpeg.w < 100 || !decode_(jpeg.data, jpeg.size, kLookSide, out) || out.w < 1 || out.h < 1) return false;
        if (jpeg.adobeRgb && !out.srgb) AdobeToSrgb(out.px.data(), out.w, out.h, out.bgr);
        if (bars) {
            const Rect r = Inside(out, (double)visible_.w / visible_.h);
            Look cut;
            cut.bgr = out.bgr;
            cut.w = r.w - 4;
            cut.h = r.h - 4;
            if (cut.w < 16 || cut.h < 16) return false;
            cut.px.resize((size_t)cut.w * cut.h * 4);
            for (int y = 0; y < cut.h; ++y) memcpy(&cut.px[(size_t)y * cut.w * 4], &out.px[((size_t)(r.y + 2 + y) * out.w + r.x + 2) * 4], (size_t)cut.w * 4);
            out = std::move(cut);
        }
        if (jpeg.orientation != orientation_) { // stored upright: turned back
            Look t;
            t.bgr = out.bgr;
            t.w = out.h;
            t.h = out.w;
            t.px.resize(out.px.size());
            for (int y = 0; y < out.h; ++y) {
                for (int x = 0; x < out.w; ++x) {
                    int u = 0, v = 0;
                    Origin(orientation_, t.w, t.h, x, y, u, v);
                    memcpy(&t.px[((size_t)v * t.w + u) * 4], &out.px[((size_t)y * out.w + x) * 4], 4);
                }
            }
            out = std::move(t);
        }
        return true;
    }

    // Where the pixel (x, y) of the upright picture is in the stored one, of w x h
    static void Origin(int orientation, int w, int h, int x, int y, int& u, int& v) {
        switch (orientation) {
            case 2: u = w - 1 - x; v = y; break;
            case 3: u = w - 1 - x; v = h - 1 - y; break;
            case 4: u = x; v = h - 1 - y; break;
            case 5: u = y; v = x; break;
            case 6: u = y; v = h - 1 - x; break;
            case 7: u = w - 1 - y; v = h - 1 - x; break;
            case 8: u = w - 1 - y; v = x; break;
            default: u = x; v = y; break;
        }
    }

    // From the sensor's linear values to the final picture, upright
    void Paint(const uint16_t (*img)[4], int stride, int rows, const Rect& area, const Match& match, bool bgr, uint8_t* out, int w, int h) const {
        const float half = 0.5f * std::hypot((float)area.w, (float)area.h), cx = 0.5f * (float)area.w, cy = 0.5f * (float)area.h;
        // Light of the corners, by distance to the center
        const bool lit = match.light[0] != 0 || match.light[1] != 0;
        std::vector<float> gain(1025);
        for (int i = 0; i <= 1024; ++i) gain[(size_t)i] = match.Gain((float)i / 1024.0f);
        static const Weights weights;
        const float* m = match.m;
        const float columns[12] = { m[0], m[3], m[6], 0, m[1], m[4], m[7], 0, m[2], m[5], m[8], 0 };
        const uint8_t *cr = match.curve[0].data(), *cg = match.curve[1].data(), *cb = match.curve[2].data();
        const int ri = bgr ? 2 : 0, bi = bgr ? 0 : 2;
        const float unit = 1.0f / half;
        // In small squares: a turned photo is read by columns, and that way what is read is still in the processor's cache
        constexpr int kSquare = 64;
        ParallelRows(h, [&](int from, int to) {
            for (int top = from; top < to; top += kSquare) for (int left = 0; left < w; left += kSquare) {
                const int bottom = (std::min)(top + kSquare, to), right = (std::min)(left + kSquare, w);
                for (int y = top; y < bottom; ++y) {
                    uint8_t* q = out + ((size_t)y * w + left) * 4;
                    int u = 0, v = 0, u1 = 0, v1 = 0;
                    Origin(orientation_, area.w, area.h, left, y, u, v);
                    Origin(orientation_, area.w, area.h, left + 1, y, u1, v1);
                    const int du = u1 - u, dv = v1 - v;
                    for (int x = left; x < right; ++x, u += du, v += dv, q += 4) {
                        float g = 1.0f, fx = ((float)u + 0.5f - cx) * unit, fy = ((float)v + 0.5f - cy) * unit;
                        if (lit) g = gain[(size_t)((std::min)(1.0f, fx * fx + fy * fy) * 1024.0f)];
                        Pixel px;
                        if (match.bent) {
                            match.Source(fx, fy);
                            fx = std::clamp(fx * half + cx - 0.5f + (float)area.x, 1.0f, (float)stride - 3.0f);
                            fy = std::clamp(fy * half + cy - 0.5f + (float)area.y, 1.0f, (float)rows - 3.0f);
                            const int ix = (int)fx, iy = (int)fy;
                            px = Pixel::Between(img + (size_t)(iy - 1) * stride + ix - 1, (size_t)stride, weights.k[(int)((fx - (float)ix) * 256.0f + 0.5f)],
                                                weights.k[(int)((fy - (float)iy) * 256.0f + 0.5f)]);
                        } else {
                            px = Pixel::At(img[(size_t)(area.y + v) * stride + area.x + u]);
                        }
                        int value[4];
                        px.Mix(columns, g, value);
                        q[ri] = cr[value[0]];
                        q[1] = cg[value[1]];
                        q[bi] = cb[value[2]];
                        q[3] = 255;
                    }
                }
            }
        });
    }

    void ReadInfo() {
        info_ = {};
        auto text = [](const char* s, size_t max) {
            std::string t(s, strnlen(s, max));
            while (!t.empty() && (unsigned char)t.back() <= ' ') t.pop_back();
            while (!t.empty() && (unsigned char)t.front() <= ' ') t.erase(t.begin());
            return t;
        };
        const libraw_iparams_t& i = raw_->idata;
        const libraw_imgother_t& s = raw_->other;
        const libraw_lensinfo_t& l = raw_->lens;
        info_.make = text(i.make, sizeof(i.make));
        info_.model = text(i.model, sizeof(i.model));
        info_.software = text(i.software, sizeof(i.software));
        info_.lens = text(l.Lens, sizeof(l.Lens));
        if (info_.lens.empty()) info_.lens = text(l.makernotes.Lens, sizeof(l.makernotes.Lens));
        info_.artist = text(s.artist, sizeof(s.artist));
        info_.description = text(s.desc, sizeof(s.desc));
        auto positive = [](double v, double max) { return v > 0 && v < max ? v : 0.0; }; // also discards NaN
        info_.iso = positive(s.iso_speed, 1e8);
        info_.shutter = positive(s.shutter, 1e6);
        info_.aperture = positive(s.aperture, 1000);
        info_.focal = positive(s.focal_len, 1e5);
        info_.focal35 = l.FocalLengthIn35mmFormat;
        info_.taken = s.timestamp > 0 ? (time_t)s.timestamp : 0;
        const libraw_gps_info_t& g = s.parsed_gps;
        if (g.gpsparsed) {
            auto degrees = [](const float* v) { return (double)v[0] + v[1] / 60.0 + v[2] / 3600.0; };
            const double lat = degrees(g.latitude), lon = degrees(g.longitude);
            if (lat >= 0 && lat <= 90 && lon >= 0 && lon <= 180 && (lat > 0 || lon > 0)) {
                info_.hasGps = true;
                info_.latitude = g.latref == 'S' ? -lat : lat;
                info_.longitude = g.longref == 'W' ? -lon : lon;
                info_.hasAltitude = g.altitude > 0 && g.altitude < 100000;
                info_.altitude = g.altref == 1 ? -g.altitude : g.altitude;
            }
        }
    }

    // Without a JPEG to look at: exposed so that the brightest parts of the photo are almost white
    static void OwnLook(const uint16_t (*img)[4], int stride, const Rect& a, Match& out) {
        detail::Distribution bright;
        const int step = (std::max)(1, a.w / 800);
        for (int y = 0; y < a.h; y += step) {
            for (int x = 0; x < a.w; x += step) {
                const uint16_t* v = img[(size_t)(a.y + y) * stride + a.x + x];
                bright.Add(detail::Coded((float)(std::max)({ v[0], v[1], v[2] }) / 65535.0f));
            }
        }
        const float white = SrgbToLinear((std::max)(0.05f, bright.Quantiles(200)[197]));
        out.curve[0].resize(65536);
        for (int i = 0; i < 65536; ++i) {
            float v = (float)i / 65535.0f / white * 0.9f;
            if (v > 0.7f) v = 0.7f + 0.3f * (1.0f - std::exp(-(v - 0.7f) / 0.3f)); // the last lights fade into white
            out.curve[0][(size_t)i] = (uint8_t)std::lround(255.0f * std::clamp(LinearToSrgb(v), 0.0f, 1.0f));
        }
        out.curve[1] = out.curve[2] = out.curve[0];
    }

    DecodeSmall decode_;
    libraw_data_t* raw_ = nullptr;
    bool broken_ = false;         // LibRaw was interrupted: it cannot be used again
    bool damaged_ = false;        // LibRaw has found errors in the data
    int width_ = 0, height_ = 0;  // as stored: not turned
    int orientation_ = 1;
    Rect visible_;                // the photo inside what LibRaw develops
    bool special_ = false;        // LibRaw turns or stretches it: its result is taken whole
    bool full_ = false;
    bool adobeRgb_ = false;
    Stored main_;                  // the JPEG that is the photo
    Stored barred_;                // the biggest one with black bars
    std::vector<Stored> previews_; // the ones with the shape of the photo, from big to small
    Info info_;
};

} // namespace pachiri_raw
