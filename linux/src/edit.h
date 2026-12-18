#pragma once
// Saving rotations, flips and crops, with the same rules as the Windows version:
//  - JPEG rotate/flip: only the EXIF orientation changes (no recompression, no quality loss)
//  - otherwise the image is re-encoded in its own format (JPEG, PNG, BMP, TIFF, WebP);
//    formats without a writer here (HEIC, AVIF, GIF, ICO) get a PNG copy
//  - overwriting is confirmed when it would lose something; copies are "_editado" / "_recorte"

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
};

struct SaveAnalysis {
    bool lossless = false;        // JPEG orientation-only path
    bool convertedToPng = false;  // the format is not written: a PNG copy is made
    std::string lossText;         // what overwriting would lose (empty = nothing)
};

struct SaveResult {
    bool ok = false;
    bool lossless = false;
    bool convertedToPng = false;
    std::string savedPath;
    std::string error;
};

SaveAnalysis AnalyzeSave(const SaveRequest& req);
SaveResult SaveImageEdit(const SaveRequest& req);
