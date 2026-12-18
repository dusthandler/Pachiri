#pragma once
// Image decoding for the Linux version: JPEG (libjpeg-turbo), PNG, WebP (also animated), GIF (animated),
// TIFF, HEIC/HEIF/AVIF (libheif), BMP and ICO. Output: premultiplied RGBA, EXIF orientation applied.

#include <cstdint>
#include <string>
#include <vector>

struct ImageFrame {
    std::vector<uint8_t> rgba; // premultiplied RGBA, width * height * 4
    int delayMs = 0;
};

struct DecodedImage {
    int width = 0, height = 0;   // size of the frames (after EXIF orientation)
    int fullWidth = 0, fullHeight = 0; // size of the image in the file (after orientation)
    bool scaled = false;         // decoded smaller than the file (JPEG preview)
    std::vector<ImageFrame> frames;
    bool animated = false;
    int pageCount = 1;           // pages in the file (multi-page TIFF, ICO sizes)
    bool hasAlpha = false;
    bool losslessSource = true;  // false for JPEG and lossy WebP
    int orientation = 1;         // EXIF orientation that was applied
    std::string format;          // "JPEG", "PNG", "WebP", "GIF", "TIFF", "HEIC", "AVIF", "BMP", "ICO"
    std::string error;           // empty on success
};

// maxW/maxH > 0: a JPEG may be decoded at a smaller size (never below maxW x maxH) for a fast first view.
// firstFrameOnly: skip the rest of an animation (thumbnails).
DecodedImage DecodeImage(const std::string& path, int maxW = 0, int maxH = 0, bool firstFrameOnly = false);

// Box-filter downscale of premultiplied RGBA so it fits in maxW x maxH (keeps aspect ratio).
void Downscale(const std::vector<uint8_t>& src, int w, int h, int maxW, int maxH,
               std::vector<uint8_t>& dst, int& outW, int& outH);

// Lowercase extension with the dot (".jpg")
std::string LowerExt(const std::string& path);
bool IsImageExtension(const std::string& ext);
bool IsVideoExtension(const std::string& ext);
inline bool IsSupportedMedia(const std::string& path) {
    std::string e = LowerExt(path);
    return IsImageExtension(e) || IsVideoExtension(e);
}

// Reads a whole file; false on error
bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out);
