// Identifiers. Each is its own type so a TrackId cannot be passed as a TrialId.
// Header only except TrackId, which src/ids/track_id.cpp implements.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sp {

// A counter id. Its minter only counts up, so a larger v is newer. The agent sees SnapshotId as
// "snap_042". mcp_codec.cpp adds and strips the prefix.
template <class Tag>
struct IntId {
    std::uint64_t v = 0;
    friend constexpr auto operator<=>(IntId, IntId) = default;
};
struct SnapshotTag {}; using SnapshotId   = IntId<SnapshotTag>;   // "snap_042"
struct WindowTag {};   using WindowId     = IntId<WindowTag>;     // one measurement window
struct TrialTag {};    using TrialId      = IntId<TrialTag>;      // one apply -> verify -> resolve cycle
struct CheckpointTag {}; using CheckpointId = IntId<CheckpointTag>; // 0 = the start of the pass (revert_all)
struct ConnTag {};     using ConnId       = IntId<ConnTag>;       // one TCP connection, hub-local
struct SeqTag {};      using Seq          = IntId<SeqTag>;        // per-sender message counter

// 128-bit random id minted once by a plugin instance and saved in its own state.
// Survives project save/load and is what makes TrackId and SessionId stable.
struct Uid128 {
    std::array<std::uint8_t, 16> bytes{};
    friend constexpr bool operator==(const Uid128&, const Uid128&) = default;
    friend constexpr auto operator<=>(const Uid128&, const Uid128&) = default;
};
struct TrackUidTag {};
struct SessionTag {};
// Uid128 tagged with what minted it, so a TrackUid cannot be passed as a SessionId.
template <class Tag> struct Uid { Uid128 u{}; friend constexpr bool operator==(const Uid&, const Uid&) = default;
                                  friend constexpr auto operator<=>(const Uid&, const Uid&) = default; };
using TrackUid  = Uid<TrackUidTag>;   // minted by a track plugin instance
using SessionId = Uid<SessionTag>;    // minted by a master plugin instance, persisted in its state

// Short id shown to the agent: "trk_" + 6 lowercase hex chars from the TrackUid.
// parse() and from_uid() are the only ways in, so every TrackId in the system matches the pattern.
class TrackId {
public:
    // nullopt unless s is exactly "trk_" and 6 chars of [0-9a-f].
    static std::optional<TrackId> parse(std::string_view s);
    // The first 3 bytes of uid as hex. Two uids that share those bytes give the same TrackId.
    static TrackId from_uid(const TrackUid& uid);
    // The full id, "trk_" included.
    const std::string& str() const noexcept { return s_; }
    friend bool operator==(const TrackId&, const TrackId&) = default;
    friend auto operator<=>(const TrackId&, const TrackId&) = default;
private:
    explicit TrackId(std::string s) : s_(std::move(s)) {}
    std::string s_;
};

} // namespace sp
