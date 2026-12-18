#include "thumbs.h"
#include "image_decode.h"
#include "platform.h"

#include "dynload.h"
#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sys/stat.h>

namespace {

// --- MD5 (for freedesktop thumbnail names) ---
struct Md5 {
    uint32_t a = 0x67452301, b = 0xefcdab89, c = 0x98badcfe, d = 0x10325476;
    static uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }
    void Block(const uint8_t* p) {
        static const uint32_t K[64] = {
            0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,
            0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,
            0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,
            0x676f02d9,0x8d2a4c8a,0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
            0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,0xf4292244,0x432aff97,
            0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,
            0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391 };
        static const int R[64] = { 7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                                   4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21 };
        uint32_t w[16];
        for (int i = 0; i < 16; ++i) w[i] = p[i * 4] | (p[i * 4 + 1] << 8) | (p[i * 4 + 2] << 16) | ((uint32_t)p[i * 4 + 3] << 24);
        uint32_t A = a, B = b, C = c, D = d;
        for (int i = 0; i < 64; ++i) {
            uint32_t F; int g;
            if (i < 16) { F = (B & C) | (~B & D); g = i; }
            else if (i < 32) { F = (D & B) | (~D & C); g = (5 * i + 1) % 16; }
            else if (i < 48) { F = B ^ C ^ D; g = (3 * i + 5) % 16; }
            else { F = C ^ (B | ~D); g = (7 * i) % 16; }
            uint32_t t = D; D = C; C = B;
            B = B + rol(A + F + K[i] + w[g], R[i]);
            A = t;
        }
        a += A; b += B; c += C; d += D;
    }
    std::string Hex(const std::string& s) {
        std::vector<uint8_t> m(s.begin(), s.end());
        uint64_t bits = (uint64_t)m.size() * 8;
        m.push_back(0x80);
        while (m.size() % 64 != 56) m.push_back(0);
        for (int i = 0; i < 8; ++i) m.push_back((uint8_t)(bits >> (8 * i)));
        for (size_t i = 0; i < m.size(); i += 64) Block(&m[i]);
        char out[33];
        uint32_t v[4] = { a, b, c, d };
        for (int i = 0; i < 16; ++i) snprintf(out + i * 2, 3, "%02x", (v[i / 4] >> (8 * (i % 4))) & 0xff);
        return out;
    }
};

std::string CacheHome() {
    const char* x = getenv("XDG_CACHE_HOME");
    return (x && *x) ? x : std::string(getenv("HOME") ? getenv("HOME") : "/tmp") + "/.cache";
}

// Reads a freedesktop thumbnail if it exists and matches the file's modification time
bool ReadCachedThumb(const std::string& path, int needPx, ThumbResult& out) {
    std::error_code ec;
    std::string abs = std::filesystem::absolute(path, ec).lexically_normal().string();
    struct stat st{};
    if (stat(abs.c_str(), &st) != 0) return false;
    std::string name = Md5().Hex(Platform::FileUri(abs)) + ".png";
    const char* dirs[] = { "x-large", "large", "normal" };
    int sizes[] = { 512, 256, 128 };
    for (int i = 2; i >= 0; --i) { // smallest folder that is big enough, else the biggest
        if (sizes[i] < needPx && i > 0) continue;
        std::string tp = CacheHome() + "/thumbnails/" + dirs[i] + "/" + name;
        FILE* f = fopen(tp.c_str(), "rb");
        if (!f) continue;
        png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        png_infop info = png ? png_create_info_struct(png) : nullptr;
        bool ok = false;
        if (png && info && !setjmp(png_jmpbuf(png))) {
            png_init_io(png, f);
            png_read_info(png, info);
            // Thumb::MTime must match the file
            png_textp texts = nullptr;
            int nt = 0;
            bool fresh = false;
            png_get_text(png, info, &texts, &nt);
            for (int k = 0; k < nt; ++k)
                if (!strcmp(texts[k].key, "Thumb::MTime") && strtoll(texts[k].text, nullptr, 10) == (long long)st.st_mtime) fresh = true;
            if (fresh) {
                png_set_expand(png); png_set_strip_16(png); png_set_gray_to_rgb(png);
                png_set_add_alpha(png, 0xFF, PNG_FILLER_AFTER);
                png_read_update_info(png, info);
                int w = (int)png_get_image_width(png, info), h = (int)png_get_image_height(png, info);
                out.rgba.resize((size_t)w * h * 4);
                std::vector<png_bytep> rows(h);
                for (int y = 0; y < h; ++y) rows[y] = &out.rgba[(size_t)y * w * 4];
                png_read_image(png, rows.data());
                for (size_t p = 0; p + 3 < out.rgba.size(); p += 4) {
                    unsigned a = out.rgba[p + 3];
                    if (a != 255) for (int k = 0; k < 3; ++k) out.rgba[p + k] = (uint8_t)((out.rgba[p + k] * a + 127) / 255);
                }
                out.w = w; out.h = h;
                ok = w > 0 && h > 0;
            }
        }
        if (png) png_destroy_read_struct(&png, info ? &info : nullptr, nullptr);
        fclose(f);
        if (ok) return true;
    }
    return false;
}

// One frame of a video at ~10% of its length, scaled to fit pxW x pxH, rotation applied
bool VideoFrame(const std::string& path, int pxW, int pxH, ThumbResult& out) {
    if (!ff::Load()) return false;
    AVFormatContext* fmt = nullptr;
    if (ff::avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return false;
    bool ok = false;
    AVCodecContext* cc = nullptr;
    AVFrame* fr = ff::av_frame_alloc();
    AVPacket* pkt = ff::av_packet_alloc();
    do {
        if (ff::avformat_find_stream_info(fmt, nullptr) < 0) break;
        const AVCodec* codec = nullptr;
        int si = ff::av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (si < 0 || !codec) break;
        AVStream* st = fmt->streams[si];
        cc = ff::avcodec_alloc_context3(codec);
        if (!cc || ff::avcodec_parameters_to_context(cc, st->codecpar) < 0) break;
        cc->thread_count = 2;
        if (ff::avcodec_open2(cc, codec, nullptr) < 0) break;
        double rot = 0;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 31, 100)
        const AVPacketSideData* sd = ff::av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
        if (sd && sd->size >= 9 * 4) rot = -ff::av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
#else
        size_t sdSize = 0;
        const uint8_t* sdData = ff::av_stream_get_side_data(st, AV_PKT_DATA_DISPLAYMATRIX, &sdSize);
        if (sdData && sdSize >= 9 * 4) rot = -ff::av_display_rotation_get(reinterpret_cast<const int32_t*>(sdData));
#endif
        if (fmt->duration > 0) {
            int64_t ts = fmt->duration / 10;
            ff::av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
        }
        bool got = false;
        for (int guard = 0; guard < 600 && !got; ++guard) {
            int r = ff::av_read_frame(fmt, pkt);
            if (r < 0) { ff::avcodec_send_packet(cc, nullptr); }
            else if (pkt->stream_index != si) { ff::av_packet_unref(pkt); continue; }
            else { ff::avcodec_send_packet(cc, pkt); ff::av_packet_unref(pkt); }
            if (ff::avcodec_receive_frame(cc, fr) == 0) got = true;
            else if (r < 0) break;
        }
        if (!got || fr->width <= 0 || fr->height <= 0) break;
        int quarter = ((int)std::lround(rot / 90.0) % 4 + 4) % 4;
        bool swap = quarter % 2 == 1;
        double sx = (double)pxW / (swap ? fr->height : fr->width), sy = (double)pxH / (swap ? fr->width : fr->height);
        double s = std::min(1.0, std::min(sx, sy));
        int ow = std::max(1, (int)std::lround(fr->width * s)), oh = std::max(1, (int)std::lround(fr->height * s));
        SwsContext* sws = ff::sws_getContext(fr->width, fr->height, (AVPixelFormat)fr->format, ow, oh, AV_PIX_FMT_RGBA,
                                         SWS_AREA, nullptr, nullptr, nullptr);
        if (!sws) break;
        std::vector<uint8_t> px((size_t)ow * oh * 4);
        uint8_t* dst[4] = { px.data(), nullptr, nullptr, nullptr };
        int ls[4] = { ow * 4, 0, 0, 0 };
        ff::sws_scale(sws, fr->data, fr->linesize, 0, fr->height, dst, ls);
        ff::sws_freeContext(sws);
        // Rotate as the player shows it (phones store portrait videos as landscape + rotation)
        if (quarter) {
            int nw = swap ? oh : ow, nh = swap ? ow : oh;
            std::vector<uint8_t> r2((size_t)nw * nh * 4);
            const uint32_t* sp = reinterpret_cast<const uint32_t*>(px.data());
            uint32_t* dp = reinterpret_cast<uint32_t*>(r2.data());
            for (int y = 0; y < oh; ++y) for (int x = 0; x < ow; ++x) {
                int dx, dy;
                if (quarter == 1) { dx = oh - 1 - y; dy = x; }          // 90° clockwise
                else if (quarter == 2) { dx = ow - 1 - x; dy = oh - 1 - y; }
                else { dx = y; dy = ow - 1 - x; }                       // 270°
                dp[(size_t)dy * nw + dx] = sp[(size_t)y * ow + x];
            }
            px.swap(r2);
            ow = nw; oh = nh;
        }
        out.w = ow; out.h = oh;
        out.rgba = std::move(px);
        ok = true;
    } while (false);
    ff::av_packet_free(&pkt);
    ff::av_frame_free(&fr);
    if (cc) ff::avcodec_free_context(&cc);
    ff::avformat_close_input(&fmt);
    return ok;
}

} // namespace

bool ThumbWorker::Make(const std::string& path, int pxW, int pxH, ThumbResult& out) {
    if (ReadCachedThumb(path, std::max(pxW, pxH), out)) {
        if (out.w > pxW * 2 || out.h > pxH * 2) {
            std::vector<uint8_t> small;
            int w, h;
            Downscale(out.rgba, out.w, out.h, pxW, pxH, small, w, h);
            out.rgba.swap(small); out.w = w; out.h = h;
        }
        return true;
    }
    if (IsVideoExtension(LowerExt(path))) return VideoFrame(path, pxW, pxH, out);
    DecodedImage d = DecodeImage(path, pxW, pxH, true);
    if (!d.error.empty() || d.frames.empty()) return false;
    int w, h;
    Downscale(d.frames[0].rgba, d.width, d.height, pxW, pxH, out.rgba, w, h);
    out.w = w; out.h = h;
    return true;
}

void ThumbWorker::Start(std::function<void()> notify) {
    notify_ = std::move(notify);
    unsigned n = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
    for (unsigned i = 0; i < n; ++i) threads_.emplace_back([this] { Loop(); });
}

void ThumbWorker::Stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
        jobs_.clear();
    }
    cv_.notify_all();
    for (auto& t : threads_) if (t.joinable()) t.join();
    threads_.clear();
}

void ThumbWorker::Reset(uint64_t generation) {
    std::lock_guard<std::mutex> lk(mu_);
    generation_ = generation;
    jobs_.clear();
    results_.clear();
}

void ThumbWorker::Request(uint64_t generation, const std::vector<std::pair<size_t, std::string>>& items, int pxW, int pxH) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (generation != generation_) { generation_ = generation; results_.clear(); }
        pxW_ = pxW; pxH_ = pxH;
        jobs_.clear();
        for (auto& it : items) {
            if (std::find(inFlight_.begin(), inFlight_.end(), it.first) != inFlight_.end()) continue;
            jobs_.push_back({ it.first, it.second });
        }
    }
    cv_.notify_all();
}

std::vector<ThumbResult> ThumbWorker::TakeResults() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<ThumbResult> r;
    r.swap(results_);
    return r;
}

void ThumbWorker::Loop() {
    for (;;) {
        Job job;
        uint64_t gen;
        int w, h;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            gen = generation_;
            w = pxW_; h = pxH_;
            inFlight_.push_back(job.index);
        }
        ThumbResult r;
        r.index = job.index;
        r.generation = gen;
        if (!Make(job.path, w, h, r)) { r.rgba.clear(); r.w = r.h = 0; }
        {
            std::lock_guard<std::mutex> lk(mu_);
            inFlight_.erase(std::find(inFlight_.begin(), inFlight_.end(), job.index));
            if (gen == generation_ && !stop_) results_.push_back(std::move(r));
        }
        if (notify_) notify_();
    }
}
