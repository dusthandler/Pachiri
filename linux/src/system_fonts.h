#pragma once
// The fonts of the system, for the characters that Inter does not have: names of files and titles of songs in Japanese,
// Korean, Arabic... fontconfig, which every desktop has, says which font is good. It is loaded with the first one.

#include <cstdint>
#include <string>

namespace SystemFonts {

// The file of a font with this character, and which one of the fonts in it. False if there is none
bool Find(uint32_t character, bool bold, std::string& file, int& index);

}
