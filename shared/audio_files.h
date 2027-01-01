#pragma once

// What Pachiri knows about audio files: which ones they are and what is shown while they play (title, artist, album and
// cover). mpv plays them, the same one of the videos. The same code for Windows and Linux.

#include <mpv/client.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "raw_files.h"

namespace pachiri_audio {

inline constexpr const char* kExtensions[] = {
    ".mp3", ".m4a", ".m4b", ".aac", ".flac", ".wav", ".ogg", ".oga", ".opus", ".wma", ".aif", ".aiff", ".aifc", ".mka",
    ".weba", ".amr", ".ac3", ".dts", ".ape", ".wv", ".mpc", ".tta", ".mp2", ".caf", ".au", ".dsf", ".dff"
};

// A path of char or of wchar_t
template <typename Char>
inline bool IsAudio(const std::basic_string<Char>& path) {
    const std::string ext = pachiri_raw::LowerExtension(path);
    return std::any_of(std::begin(kExtensions), std::end(kExtensions), [&](const char* e) { return ext == e; });
}

// ------------------------------------------------------------------------------------------------ tags
struct Tags { std::string title, artist, album; };

// From mpv's "metadata": the names of the fields come as each format writes them ("artist", "ARTIST", "Artist")
inline Tags ReadTags(const mpv_node* metadata) {
    Tags tags;
    if (!metadata || metadata->format != MPV_FORMAT_NODE_MAP || !metadata->u.list) return tags;
    auto same = [](const char* a, const char* b) {
        for (; *a && *b; ++a, ++b) if ((*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) != *b) return false;
        return *a == *b;
    };
    std::string albumArtist;
    for (int i = 0; i < metadata->u.list->num; ++i) {
        const char* key = metadata->u.list->keys[i];
        const mpv_node& v = metadata->u.list->values[i];
        if (v.format != MPV_FORMAT_STRING || !v.u.string) continue;
        if (same(key, "title")) tags.title = v.u.string;
        else if (same(key, "artist")) tags.artist = v.u.string;
        else if (same(key, "album")) tags.album = v.u.string;
        else if (same(key, "album_artist")) albumArtist = v.u.string;
    }
    if (tags.artist.empty()) tags.artist = albumArtist;
    for (std::string* s : { &tags.title, &tags.artist, &tags.album }) { // one line each
        for (char& c : *s) if ((unsigned char)c < ' ') c = ' ';
        while (!s->empty() && s->back() == ' ') s->pop_back();
    }
    return tags;
}

// ------------------------------------------------------------------------------------------------ cover
struct Cover {
    int w = 0, h = 0;
    std::vector<uint8_t> px; // B, G, R, 255
    bool empty() const { return px.empty(); }
};

// From what the command "screenshot-raw video" gives back: the cover, at its own size, or smaller if its longest side is
// bigger than `side` (there are covers of 3000 x 3000, and it is seen much smaller)
inline Cover ReadCover(const mpv_node* shot, int side) {
    Cover out;
    if (!shot || shot->format != MPV_FORMAT_NODE_MAP || !shot->u.list) return out;
    int64_t w = 0, h = 0, stride = 0;
    const mpv_byte_array* data = nullptr;
    for (int i = 0; i < shot->u.list->num; ++i) {
        const char* key = shot->u.list->keys[i];
        const mpv_node& v = shot->u.list->values[i];
        if (v.format == MPV_FORMAT_INT64 && !strcmp(key, "w")) w = v.u.int64;
        else if (v.format == MPV_FORMAT_INT64 && !strcmp(key, "h")) h = v.u.int64;
        else if (v.format == MPV_FORMAT_INT64 && !strcmp(key, "stride")) stride = v.u.int64;
        else if (v.format == MPV_FORMAT_BYTE_ARRAY && !strcmp(key, "data")) data = v.u.ba;
    }
    if (!data || w <= 0 || h <= 0 || w > 16384 || h > 16384 || stride < w * 4 || data->size < (size_t)(stride * (h - 1) + w * 4)) return out;
    const uint8_t* src = static_cast<const uint8_t*>(data->data);
    const double k = std::min(1.0, (double)side / (double)std::max(w, h));
    out.w = std::max(1, (int)((double)w * k + 0.5));
    out.h = std::max(1, (int)((double)h * k + 0.5));
    out.px.resize((size_t)out.w * out.h * 4);
    for (int y = 0; y < out.h; ++y) {
        // Every pixel is the average of the ones it stands for
        const int64_t y0 = y * h / out.h, y1 = std::max(y0 + 1, (y + 1) * h / out.h);
        for (int x = 0; x < out.w; ++x) {
            const int64_t x0 = x * w / out.w, x1 = std::max(x0 + 1, (x + 1) * w / out.w);
            uint32_t sum[3] = { 0, 0, 0 };
            for (int64_t sy = y0; sy < y1; ++sy) {
                const uint8_t* p = src + sy * stride + x0 * 4;
                for (int64_t sx = x0; sx < x1; ++sx, p += 4) for (int c = 0; c < 3; ++c) sum[c] += p[c];
            }
            const uint32_t n = (uint32_t)((y1 - y0) * (x1 - x0));
            uint8_t* d = &out.px[((size_t)y * out.w + x) * 4];
            for (int c = 0; c < 3; ++c) d[c] = (uint8_t)((sum[c] + n / 2) / n);
            d[3] = 255;
        }
    }
    return out;
}

} // namespace pachiri_audio
