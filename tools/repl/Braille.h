#pragma once

#include <string>

namespace ideath { namespace repl {

// A Braille character is a 2-column × 4-row dot grid.  kBrailleDots[row][col]
// is the bit of one dot in the character's code, U+2800 + bits.
constexpr int kBrailleRows = 4;
constexpr int kBrailleCols = 2;
constexpr int kBrailleDots[kBrailleRows][kBrailleCols] = {
    { 0x01, 0x08 },
    { 0x02, 0x10 },
    { 0x04, 0x20 },
    { 0x40, 0x80 },
};

/// The character with dots `bits` (0–255) as UTF-8 (three bytes over all of
/// U+2800–U+28FF).
inline std::string brailleUtf8(int bits)
{
    return { static_cast<char>(0xE2), static_cast<char>(0xA0 | (bits >> 6)),
             static_cast<char>(0x80 | (bits & 0x3F)) };
}

}} // namespace ideath::repl
