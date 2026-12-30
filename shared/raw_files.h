#pragma once

// What Pachiri has to know about RAW files without LibRaw: which files they are, which ones are the same photo as a
// JPG of their folder, and the data of the shot, to write it in the copies. The same code for Windows and Linux.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <numeric>
#include <string>
#include <unordered_map>
#include <vector>

namespace pachiri_raw {

// ".gpr" (GoPro) and the newest Nikon compression can only be seen through their JPEG: LibRaw does not develop them
inline constexpr const char* kExtensions[] = {
    ".cr2", ".cr3", ".crw", ".nef", ".nrw", ".arw", ".sr2", ".srf", ".raf", ".rw2", ".rwl", ".orf", ".ori", ".pef",
    ".ptx", ".dng", ".srw", ".3fr", ".fff", ".iiq", ".mrw", ".erf", ".kdc", ".dcr", ".mef", ".mos", ".gpr", ".raw"
};

// These functions take paths of char or of wchar_t: whichever the system uses

template <typename Char>
inline std::basic_string<Char> FileName(const std::basic_string<Char>& path) {
    size_t i = path.size();
    while (i > 0 && path[i - 1] != '/' && path[i - 1] != '\\') --i;
    return path.substr(i);
}

// Extension in lower case, with its dot
template <typename Char>
inline std::string LowerExtension(const std::basic_string<Char>& path) {
    std::string ext;
    for (size_t i = path.size(); i > 0; --i) {
        const Char c = path[i - 1];
        if (c == '/' || c == '\\' || c > 127 || ext.size() > 8) break;
        ext.insert(ext.begin(), (char)(c >= 'A' && c <= 'Z' ? c + 32 : c));
        if (c == '.') return ext;
    }
    return {};
}

template <typename Char>
inline bool IsRaw(const std::basic_string<Char>& path) {
    const std::string ext = LowerExtension(path);
    return std::any_of(std::begin(kExtensions), std::end(kExtensions), [&](const char* e) { return ext == e; });
}

// ------------------------------------------------------------------------------------------------ RAW + JPG
// What the two halves of a photo have in common: "DSC_1.NEF" and "dsc_1.jpg" -> "dsc_1". Google phones add something
// more: "PXL_2026.RAW-01.COVER.jpg" and "PXL_2026.RAW-02.ORIGINAL.dng"
template <typename Char>
inline std::basic_string<Char> SharedName(const std::basic_string<Char>& path) {
    std::basic_string<Char> name = FileName(path);
    for (Char& c : name) if (c >= 'A' && c <= 'Z') c = (Char)(c + 32);
    const size_t dot = name.find_last_of((Char)'.');
    if (dot != name.npos) name.resize(dot);
    static const Char kGoogle[] = { '.', 'r', 'a', 'w', '-', '0', 0 };
    const size_t google = name.find(kGoogle);
    if (google != name.npos) name.resize(google);
    return name;
}

// The photos of a folder that are twice: as RAW and as the JPG (or HEIC...) that the camera made with it
template <typename Char>
class Twins {
public:
    using Path = std::basic_string<Char>;

    // `isPhoto` says which files, of those that are not RAW, are photos
    template <typename IsPhoto>
    void Find(const std::vector<Path>& files, IsPhoto&& isPhoto) {
        pairs_.clear();
        pairOf_.clear();
        std::unordered_map<Path, Pair> found; // by the name they share
        for (const Path& f : files) if (IsRaw(f)) found[SharedName(f)].raws.push_back(f);
        if (found.empty()) return;
        for (const Path& f : files) {
            if (IsRaw(f) || !isPhoto(f)) continue;
            const auto it = found.find(SharedName(f));
            if (it == found.end()) continue;
            Path& photo = it->second.photo;
            if (photo.empty() || (!IsJpeg(photo) && IsJpeg(f))) photo = f; // the camera's, rather than an edited one
        }
        for (auto& [name, pair] : found) {
            if (pair.photo.empty()) continue;
            pairOf_[Key(pair.photo)] = pairs_.size();
            for (const Path& raw : pair.raws) pairOf_[Key(raw)] = pairs_.size();
            pairs_.push_back(std::move(pair));
        }
    }

    // That file is no longer there
    void Remove(const Path& file) {
        const auto it = pairOf_.find(Key(file));
        if (it == pairOf_.end()) return;
        Pair& pair = pairs_[it->second];
        pairOf_.erase(it);
        if (Key(pair.photo) == Key(file)) pair.photo.clear();
        pair.raws.erase(std::remove_if(pair.raws.begin(), pair.raws.end(), [&](const Path& raw) { return Key(raw) == Key(file); }), pair.raws.end());
        if (!pair.photo.empty() && !pair.raws.empty()) return;
        pairOf_.erase(Key(pair.photo)); // what is left of it is not twice any more
        for (const Path& raw : pair.raws) pairOf_.erase(Key(raw));
    }

    bool Any() const { return !pairOf_.empty(); }

    // The other files of the same photo
    std::vector<Path> Others(const Path& file) const {
        std::vector<Path> out;
        const auto it = pairOf_.find(Key(file));
        if (it == pairOf_.end()) return out;
        const Pair& pair = pairs_[it->second];
        if (Key(pair.photo) != Key(file)) out.push_back(pair.photo);
        for (const Path& raw : pair.raws) if (Key(raw) != Key(file)) out.push_back(raw);
        return out;
    }
    bool Same(const Path& a, const Path& b) const {
        const auto i = pairOf_.find(Key(a)), j = pairOf_.find(Key(b));
        return i != pairOf_.end() && j != pairOf_.end() && i->second == j->second;
    }

    // Leaves each photo only once in the list: the JPG, or `keep` if it is that photo
    void Join(std::vector<Path>& files, const Path& keep) const {
        files.erase(std::remove_if(files.begin(), files.end(), [&](const Path& f) {
            const auto it = pairOf_.find(Key(f));
            if (it == pairOf_.end()) return false;
            return Key(f) != Key(Same(f, keep) ? keep : pairs_[it->second].photo);
        }), files.end());
    }

private:
    // For Windows, "C:\Fotos\A.NEF" and "c:\fotos\a.nef" are the same file
    static Path Key(Path p) {
        if constexpr (sizeof(Char) > 1) for (Char& c : p) if (c >= 'A' && c <= 'Z') c = (Char)(c + 32);
        return p;
    }
    static bool IsJpeg(const Path& f) { const std::string e = LowerExtension(f); return e == ".jpg" || e == ".jpeg"; }
    struct Pair { Path photo; std::vector<Path> raws; };
    std::vector<Pair> pairs_;
    std::unordered_map<Path, size_t> pairOf_;
};

// ------------------------------------------------------------------------------------------------ data of the shot
struct Info {
    std::string make, model, lens, artist, description, software;
    double iso = 0, shutter = 0, aperture = 0, focal = 0; // seconds, f-number, mm. 0: not known
    int focal35 = 0;
    time_t taken = 0;                                     // local time, as the camera had it
    bool hasGps = false, hasAltitude = false;
    double latitude = 0, longitude = 0, altitude = 0;
};

namespace detail {

using Bytes = std::vector<uint8_t>;

inline void Put(Bytes& b, uint32_t v, int size) { for (int i = 0; i < size; ++i) b.push_back((uint8_t)(v >> (8 * i))); }

struct Field {
    uint16_t tag, type; // types: 1 byte, 2 text, 3 short, 4 long, 5 fraction, 7 anything
    uint32_t count;
    Bytes data;
};
inline Field Text(uint16_t tag, const std::string& s) {
    Field f{ tag, 2, (uint32_t)s.size() + 1, Bytes(s.begin(), s.end()) };
    f.data.push_back(0);
    return f;
}
inline Field Number(uint16_t tag, uint16_t type, uint32_t v) {
    Field f{ tag, type, 1, {} };
    Put(f.data, v, type == 1 ? 1 : type == 3 ? 2 : 4);
    return f;
}
inline Field Fractions(uint16_t tag, std::initializer_list<double> values) {
    Field f{ tag, 5, (uint32_t)values.size(), {} };
    for (const double v : values) {
        uint32_t top, bottom = 1000;
        if (v > 0 && v < 0.3) { top = 1; bottom = (uint32_t)std::lround(1.0 / v); } // 1/200 s, as everybody writes it
        else top = (uint32_t)std::llround(v * bottom);
        const uint32_t d = std::gcd(top, bottom);
        Put(f.data, top / d, 4);
        Put(f.data, bottom / d, 4);
    }
    return f;
}

// A directory of fields, which have to come in order, to be placed `at` bytes from the beginning. What does not fit in
// a field goes behind
inline Bytes Directory(const std::vector<Field>& fields, size_t at) {
    Bytes out, behind;
    const size_t end = at + 2 + fields.size() * 12 + 4;
    Put(out, (uint32_t)fields.size(), 2);
    for (const Field& f : fields) {
        Put(out, f.tag, 2);
        Put(out, f.type, 2);
        Put(out, f.count, 4);
        if (f.data.size() <= 4) {
            out.insert(out.end(), f.data.begin(), f.data.end());
            out.resize(out.size() + 4 - f.data.size());
        } else {
            Put(out, (uint32_t)(end + behind.size()), 4);
            behind.insert(behind.end(), f.data.begin(), f.data.end());
            if (behind.size() % 2) behind.push_back(0);
        }
    }
    Put(out, 0, 4);
    out.insert(out.end(), behind.begin(), behind.end());
    return out;
}

} // namespace detail

// The data of the shot as the EXIF block of a JPEG of w x h pixels
inline std::vector<uint8_t> ExifBlock(const Info& d, int w, int h, int orientation) {
    using namespace detail;
    std::string date;
    if (d.taken > 0) {
        std::tm t{};
#ifdef _WIN32
        localtime_s(&t, &d.taken);
#else
        localtime_r(&d.taken, &t);
#endif
        char text[32];
        if (std::strftime(text, sizeof(text), "%Y:%m:%d %H:%M:%S", &t)) date = text;
    }

    std::vector<Field> shot;
    if (d.shutter > 0) shot.push_back(Fractions(0x829A, { d.shutter }));
    if (d.aperture > 0) shot.push_back(Fractions(0x829D, { d.aperture }));
    if (d.iso > 0) shot.push_back(Number(0x8827, 3, (uint32_t)(std::min)(d.iso, 65535.0)));
    shot.push_back({ 0x9000, 7, 4, { '0', '2', '3', '2' } });
    if (!date.empty()) { shot.push_back(Text(0x9003, date)); shot.push_back(Text(0x9004, date)); }
    if (d.focal > 0) shot.push_back(Fractions(0x920A, { d.focal }));
    shot.push_back(Number(0xA001, 3, 1)); // sRGB
    shot.push_back(Number(0xA002, 4, (uint32_t)w));
    shot.push_back(Number(0xA003, 4, (uint32_t)h));
    if (d.focal35 > 0) shot.push_back(Number(0xA405, 3, (uint32_t)d.focal35));
    if (!d.lens.empty()) shot.push_back(Text(0xA434, d.lens));

    std::vector<Field> place;
    if (d.hasGps) {
        auto degrees = [](uint16_t tag, double v) {
            v = std::fabs(v);
            const double minutes = (v - std::floor(v)) * 60.0;
            return Fractions(tag, { std::floor(v), std::floor(minutes), (minutes - std::floor(minutes)) * 60.0 });
        };
        place.push_back({ 0x0000, 1, 4, { 2, 3, 0, 0 } });
        place.push_back(Text(0x0001, d.latitude < 0 ? "S" : "N"));
        place.push_back(degrees(0x0002, d.latitude));
        place.push_back(Text(0x0003, d.longitude < 0 ? "W" : "E"));
        place.push_back(degrees(0x0004, d.longitude));
        if (d.hasAltitude) {
            place.push_back(Number(0x0005, 1, d.altitude < 0 ? 1 : 0));
            place.push_back(Fractions(0x0006, { std::fabs(d.altitude) }));
        }
    }

    auto main = [&](size_t shotAt, size_t placeAt) {
        std::vector<Field> f;
        if (!d.description.empty()) f.push_back(Text(0x010E, d.description));
        if (!d.make.empty()) f.push_back(Text(0x010F, d.make));
        if (!d.model.empty()) f.push_back(Text(0x0110, d.model));
        f.push_back(Number(0x0112, 3, (uint32_t)orientation));
        if (!d.software.empty()) f.push_back(Text(0x0131, d.software));
        if (!date.empty()) f.push_back(Text(0x0132, date));
        if (!d.artist.empty()) f.push_back(Text(0x013B, d.artist));
        f.push_back(Number(0x8769, 4, (uint32_t)shotAt));
        if (!place.empty()) f.push_back(Number(0x8825, 4, (uint32_t)placeAt));
        return Directory(f, 8);
    };
    const size_t shotAt = 8 + main(0, 0).size(), placeAt = shotAt + Directory(shot, 0).size();
    Bytes out = { 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0 };
    for (const Bytes& part : { main(shotAt, placeAt), Directory(shot, shotAt), place.empty() ? Bytes() : Directory(place, placeAt) }) {
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

// The same JPEG with that EXIF block and without the one it had, nor what depends on where things are inside the file
inline std::vector<uint8_t> WithExif(const uint8_t* jpeg, size_t size, const std::vector<uint8_t>& exif) {
    std::vector<uint8_t> out = { 0xFF, 0xD8, 0xFF, 0xE1, (uint8_t)((exif.size() + 2) >> 8), (uint8_t)(exif.size() + 2) };
    out.reserve(size + exif.size() + 6);
    out.insert(out.end(), exif.begin(), exif.end());
    size_t p = 2;
    while (p + 4 <= size && jpeg[p] == 0xFF && jpeg[p + 1] != 0xDA) {
        if (jpeg[p + 1] == 0xFF) { ++p; continue; }
        const size_t length = 2 + (((size_t)jpeg[p + 2] << 8) | jpeg[p + 3]);
        if (p + length > size) break;
        const bool old = jpeg[p + 1] == 0xE1 || (jpeg[p + 1] == 0xE2 && length > 8 && !memcmp(jpeg + p + 4, "MPF", 4));
        if (!old) out.insert(out.end(), jpeg + p, jpeg + p + length);
        p += length;
    }
    out.insert(out.end(), jpeg + (std::min)(p, size), jpeg + size);
    return out;
}

} // namespace pachiri_raw
