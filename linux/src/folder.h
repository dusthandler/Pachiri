#pragma once
// Files of a folder that Pachiri can open, in "natural" order (2 before 10), like the Windows Explorer.

#include "image_decode.h"
#include "../../shared/audio_files.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <vector>

// Natural comparison: case-insensitive for ASCII, runs of digits compared as numbers
inline bool NaturalLess(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[j];
        if (isdigit(ca) && isdigit(cb)) {
            size_t i0 = i, j0 = j;
            while (i0 < a.size() && a[i0] == '0') ++i0;
            while (j0 < b.size() && b[j0] == '0') ++j0;
            size_t i1 = i0, j1 = j0;
            while (i1 < a.size() && isdigit((unsigned char)a[i1])) ++i1;
            while (j1 < b.size() && isdigit((unsigned char)b[j1])) ++j1;
            size_t la = i1 - i0, lb = j1 - j0;
            if (la != lb) return la < lb;
            int c = a.compare(i0, la, b, j0, lb);
            if (c != 0) return c < 0;
            i = i1; j = j1;
            continue;
        }
        int la = tolower(ca), lb = tolower(cb);
        if (la != lb) return la < lb;
        ++i; ++j;
    }
    if ((a.size() - i) != (b.size() - j)) return (a.size() - i) < (b.size() - j);
    return a < b;
}

// The files of a folder to go through with the arrows, sorted: photos and videos. Audio files are apart: they only come
// with another one of them, or when there is nothing else in the folder. Hidden files are left out unless it is the one opened.
inline std::vector<std::string> ListMedia(const std::string& fileOrFolder) {
    namespace fs = std::filesystem;
    std::vector<std::string> out, audios;
    std::error_code ec;
    const fs::path p(fileOrFolder);
    const bool isFolder = fs::is_directory(p, ec);
    fs::path dir = isFolder ? p : p.parent_path();
    if (dir.empty()) dir = ".";
    const std::string self = isFolder ? std::string() : p.filename().string();
    const bool wantsAudio = !isFolder && pachiri_audio::IsAudio(fileOrFolder);
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (!it->is_regular_file(ec2)) continue;
        std::string name = it->path().filename().string();
        if (name.empty() || (name[0] == '.' && name != self)) continue;
        if (!wantsAudio && IsPictureFile(name)) out.push_back(it->path().string());
        else if ((wantsAudio || isFolder) && pachiri_audio::IsAudio(name)) audios.push_back(it->path().string());
    }
    if (out.empty()) out = std::move(audios);
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        return NaturalLess(fs::path(a).filename().string(), fs::path(b).filename().string());
    });
    return out;
}
