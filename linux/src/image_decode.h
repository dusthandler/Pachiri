#pragma once
// Image decoding for the Linux version: JPEG (libjpeg-turbo), PNG, WebP (also animated), GIF (animated),
// TIFF, HEIC/HEIF/AVIF (libheif), BMP, ICO and camera RAW files (LibRaw). Output: premultiplied RGBA in sRGB, EXIF
// orientation applied.

#include "color.h"
#include "../../shared/raw_files.h"

#include <atomic>
#include <cstdint>
#include <memory>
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
    std::string format;          // "JPEG", "PNG", "WebP", "GIF", "TIFF", "HEIC", "AVIF", "BMP", "ICO", "RAW"
    bool managed = false;        // the file said what its colors are, and they have been believed
    color::Profile profile;      // of these pixels, when it was asked to leave their colors as they are in the file
    bool straight = false;       // not multiplied by their alpha (DecodeToSave)
    std::string error;           // empty on success
    bool unreadable = false;     // it failed because the file could not be read: trying again can help

    // RAW files
    std::shared_ptr<const pachiri_raw::Info> raw; // data of the shot; null for everything else
    int jpegWidth = 0, jpegHeight = 0; // the JPEG that the camera put inside, upright; 0 if there is none
    bool jpegIsFull = false;     // it has every pixel of the photo
    bool developed = false;      // these pixels come from the sensor's data, not from that JPEG
};

// maxW/maxH > 0: a JPEG may be decoded at a smaller size (never below maxW x maxH) for a fast first view, and a RAW is
// shown with the JPEG inside it.
// firstFrameOnly: skip the rest of an animation (thumbnails).
// develop: a RAW at full size is made from the sensor's data although the JPEG inside is as big. `cancel` stops it.
DecodedImage DecodeImage(const std::string& path, int maxW = 0, int maxH = 0, bool firstFrameOnly = false,
                         bool develop = false, const std::atomic<bool>* cancel = nullptr);
// Whole, first frame, not multiplied by its alpha and with the colors as they are in the file, to save it again without
// losing anything: `profile` says what those colors mean. (If the copy cannot have them, as with CMYK, they are converted.)
DecodedImage DecodeToSave(const std::string& path);

// JPEG in memory. orientation 0: the one its EXIF data says
bool DecodeJpeg(const uint8_t* data, size_t size, int maxW, int maxH, int orientation, DecodedImage& out,
                bool keepColors = false);

// Box-filter downscale of premultiplied RGBA so it fits in maxW x maxH (keeps aspect ratio).
void Downscale(const std::vector<uint8_t>& src, int w, int h, int maxW, int maxH,
               std::vector<uint8_t>& dst, int& outW, int& outH);

// Lowercase extension with the dot (".jpg")
std::string LowerExt(const std::string& path);
bool IsImageExtension(const std::string& ext); // without the RAW ones: pachiri_raw::IsRaw
bool IsVideoExtension(const std::string& ext);
inline bool IsPictureFile(const std::string& path) { // or video
    std::string e = LowerExt(path);
    return IsImageExtension(e) || IsVideoExtension(e) || pachiri_raw::IsRaw(path);
}

// Reads a whole file; false on error
bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out);

// ---- raw_decode.cpp
bool DecodeRaw(const std::string& path, int maxW, int maxH, bool develop, const std::atomic<bool>* cancel, DecodedImage& out);
// The JPEG of the camera with every pixel of the photo, and the EXIF orientation it needs. False if there is none, or if
// its colors are not the usual ones
bool ReadRawJpeg(const std::string& path, std::vector<uint8_t>& jpeg, int& w, int& h, int& orientation);
