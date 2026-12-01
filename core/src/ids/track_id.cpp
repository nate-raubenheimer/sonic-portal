// Implements TrackId from sp/ids.h.
#include "sp/ids.h"

#include <algorithm>

namespace sp {

namespace {
constexpr std::string_view kPrefix = "trk_";
constexpr std::size_t kHexChars = 6;
constexpr std::string_view kHex = "0123456789abcdef";
} // namespace

std::optional<TrackId> TrackId::parse(std::string_view s) {
    if (s.size() != kPrefix.size() + kHexChars || !s.starts_with(kPrefix)) return std::nullopt;
    auto hex = s.substr(kPrefix.size());
    if (!std::all_of(hex.begin(), hex.end(), [](char c) { return kHex.find(c) != std::string_view::npos; }))
        return std::nullopt;
    return TrackId{std::string(s)};
}

TrackId TrackId::from_uid(const TrackUid& uid) {
    std::string s(kPrefix);
    for (std::size_t i = 0; i < kHexChars / 2; ++i) {
        s += kHex[uid.u.bytes[i] >> 4];
        s += kHex[uid.u.bytes[i] & 0xF];
    }
    return TrackId{std::move(s)};
}

} // namespace sp
