#pragma once
// Saving rotations, flips and crops, with the same rules as the Windows version:
//  - JPEG rotate/flip: only the EXIF orientation changes (no recompression, no quality loss)
//  - otherwise the image is re-encoded in its own format (JPEG, PNG, BMP, TIFF, WebP);
//    formats without a writer here (HEIC, AVIF, GIF, ICO) get a PNG copy
//  - a RAW is never touched: it gets a JPEG copy, which is the camera's own JPEG if it has only been turned
//  - overwriting is confirmed when it would lose something; copies are "_editado" / "_recorte"

#include "image_decode.h"

#include <memory>
#include <string>

struct SaveRequest {
    std::string path;
    std::string format;        // DecodedImage::format of the file
    int rotationSteps = 0;     // quarter turns clockwise (0..3), on the displayed image
    bool flipH = false;        // applied after the rotation
    bool hasCrop = false;      // crop rectangle in displayed (rotated) coordinates
    int cropX = 0, cropY = 0, cropW = 0, cropH = 0;
    bool overwrite = false;
    int pageCount = 1;
    bool animated = false;
    std::shared_ptr<const pachiri_raw::Info> raw;  // RAW: data of the shot, for the copy
    std::shared_ptr<const DecodedImage> pixels;    // RAW: the photo at full size, if it is already there
};

struct SaveAnalysis {
    bool lossless = false;        // JPEG orientation-only path
    bool onlyCopy = false;        // the file cannot be overwritten: a copy is made in another format
    std::string lossText;         // what overwriting would lose (empty = nothing)
};

struct SaveResult {
    bool ok = false;
    bool lossless = false;
    std::string savedPath;
    std::string error;
};

SaveAnalysis AnalyzeSave(const SaveRequest& req);
SaveResult SaveImageEdit(const SaveRequest& req);
