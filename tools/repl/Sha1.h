#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ideath { namespace repl {

/// SHA-1 (FIPS 180-4), which the WebSocket handshake asks for (RFC 6455 §4.2.2).
/// Not for anything that needs a secure hash.
inline std::array<uint8_t, 20> sha1(std::string message)
{
    const auto rotl = [](uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };

    // Padding: a 1 bit, zeros up to 8 bytes short of a block, the length in bits
    const uint64_t bitLength = static_cast<uint64_t>(message.size()) * 8;
    message += static_cast<char>(0x80);
    while (message.size() % 64 != 56)
        message += '\0';
    for (int shift = 56; shift >= 0; shift -= 8)
        message += static_cast<char>((bitLength >> shift) & 0xFF);

    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };

    for (size_t block = 0; block < message.size(); block += 64)
    {
        uint32_t w[80];
        for (size_t t = 0; t < 16; ++t)
        {
            w[t] = 0;
            for (size_t i = 0; i < 4; ++i)
                w[t] = (w[t] << 8) | static_cast<uint8_t>(message[block + 4 * t + i]);
        }
        for (size_t t = 16; t < 80; ++t)
            w[t] = rotl(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1);

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (size_t t = 0; t < 80; ++t)
        {
            uint32_t f, k;
            if (t < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999; }
            else if (t < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
            else if (t < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else             { f = b ^ c ^ d;                   k = 0xCA62C1D6; }

            const uint32_t next = rotl(a, 5) + f + e + k + w[t];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = next;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }

    std::array<uint8_t, 20> digest{};
    for (size_t i = 0; i < digest.size(); ++i)
        digest[i] = static_cast<uint8_t>(h[i / 4] >> (24 - 8 * (i % 4)));
    return digest;
}

}} // namespace ideath::repl
