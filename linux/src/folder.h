#pragma once
// Files of a folder that Pachiri can open, in "natural" order (2 before 10), like the Windows Explorer.

#include "image_decode.h"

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

// Media files of the folder containing `file`, sorted. Hidden files are left out unless it is the one opened.
inline std::vector<std::string> ListFolderMedia(const std::string& file) {
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    std::error_code ec;
    fs::path p(file);
    fs::path dir = p.parent_path();
    if (dir.empty()) dir = ".";
    std::string self = p.filename().string();
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (!it->is_regular_file(ec2)) continue;
        std::string name = it->path().filename().string();
        if (name.empty() || (name[0] == '.' && name != self)) continue;
        if (!IsSupportedMedia(name)) continue;
        out.push_back(it->path().string());
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        return NaturalLess(fs::path(a).filename().string(), fs::path(b).filename().string());
    });
    return out;
}
