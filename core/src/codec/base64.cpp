// Implements base64_encode and base64_decode from sp/wire_codec.h. window_result carries its cell
// matrix in this encoding.
#include <array>
#include "sp/wire_codec.h"

namespace sp {
namespace {

constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::uint8_t kNone = 0xff;   // kValues entry for a byte outside kAlphabet, '=' included

constexpr std::array<std::uint8_t, 256> kValues = [] {
    std::array<std::uint8_t, 256> t{};
    t.fill(kNone);
    for (std::size_t i = 0; i < kAlphabet.size(); ++i) t[static_cast<unsigned char>(kAlphabet[i])] = static_cast<std::uint8_t>(i);
    return t;
}();

} // namespace

std::string base64_encode(std::span<const std::byte> bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 3 <= bytes.size(); i += 3) {
        const auto n = std::to_integer<std::uint32_t>(bytes[i]) << 16 | std::to_integer<std::uint32_t>(bytes[i + 1]) << 8 |
                       std::to_integer<std::uint32_t>(bytes[i + 2]);
        out += kAlphabet[n >> 18 & 63];
        out += kAlphabet[n >> 12 & 63];
        out += kAlphabet[n >> 6 & 63];
        out += kAlphabet[n & 63];
    }
    const std::size_t rest = bytes.size() - i;
    if (rest > 0) {
        std::uint32_t n = std::to_integer<std::uint32_t>(bytes[i]) << 16;
        if (rest == 2) n |= std::to_integer<std::uint32_t>(bytes[i + 1]) << 8;
        out += kAlphabet[n >> 18 & 63];
        out += kAlphabet[n >> 12 & 63];
        out += rest == 2 ? kAlphabet[n >> 6 & 63] : '=';
        out += '=';
    }
    return out;
}

std::optional<std::vector<std::byte>> base64_decode(std::string_view text) {
    if (text.size() % 4 != 0) return std::nullopt;
    const std::size_t pad = text.ends_with("==") ? 2 : text.ends_with('=') ? 1 : 0;
    std::vector<std::byte> out;
    out.reserve(text.size() / 4 * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        const bool last = i + 4 == text.size();
        // Only the last quartet may hold padding. A '=' anywhere else maps to kNone and is refused.
        const std::size_t digits = last ? 4 - pad : 4;
        std::uint32_t n = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            std::uint32_t d = 0;
            if (k < digits) {
                d = kValues[static_cast<unsigned char>(text[i + k])];
                if (d == kNone) return std::nullopt;
            }
            n = n << 6 | d;
        }
        // Bits that padding drops must be zero, so every byte string has exactly one encoding.
        if ((digits == 2 && (n & 0xffff) != 0) || (digits == 3 && (n & 0xff) != 0)) return std::nullopt;
        out.push_back(static_cast<std::byte>(n >> 16));
        if (digits >= 3) out.push_back(static_cast<std::byte>(n >> 8 & 0xff));
        if (digits == 4) out.push_back(static_cast<std::byte>(n & 0xff));
    }
    return out;
}

} // namespace sp
