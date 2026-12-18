#pragma once
// Information panel ("Detalles"): same sections as the Windows version, from EXIF (libexif) and the file.

#include <string>
#include <utility>
#include <vector>

struct PropSection {
    std::string title;
    std::vector<std::pair<std::string, std::string>> rows; // label, value
};

std::vector<PropSection> LoadImageDetails(const std::string& path, const std::string& format, int dispW, int dispH,
                                          bool animated, int frameCount, int pageCount);
std::string SerializeDetails(const std::vector<PropSection>& sections);
std::string FormatBytes(unsigned long long n);
