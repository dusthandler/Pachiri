#pragma once
// The colors of a photo. Its file can say what its numbers mean with a color profile: Display P3 in the photos of an
// iPhone, Adobe RGB in the ones of many cameras, CMYK in the ones made for printing... Pachiri works in sRGB, the
// colors of a normal screen, so all of those have to be converted, or they look dull.
//
// Almost every photo is in sRGB, and is left alone. The usual profiles are converted here, and the complicated ones (CMYK,
// profiles made of tables) with Little CMS (lcms2), loaded with the first photo that needs it.

#include <cstdint>
#include <vector>

namespace color {

using Profile = std::vector<uint8_t>; // ICC, as it comes in the file

enum class Space {
    Unknown, // no profile, or one that makes no sense
    Srgb,    // nothing to convert
    Rgb, Gray, Cmyk
};
Space SpaceOf(const Profile& profile);

// To sRGB, each pixel in its place, 4 bytes for each. They come as the profile says: RGBA (the alpha is not touched, and
// the colors must not be multiplied by it), gray in the first byte, or CMYK upside down, as JPEGs have it.
// False: they could not be converted, and are still as they were.
bool ToSrgb(const Profile& profile, uint8_t* px, int w, int h);

// Profiles for the files that say it in another way. Empty if it is sRGB, or something that is not known.
Profile FromCicp(int primaries, int transfer); // the numbers of ITU-T H.273: HEIC and AVIF
struct Chromaticities { double xy[8]; }; // x and y of white, red, green and blue
Profile FromGamma(double gamma, const Chromaticities* c); // PNG. Without chromaticities, the ones of sRGB

} // namespace color
