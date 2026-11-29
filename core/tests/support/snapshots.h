// Test fixtures that build snapshots through SnapshotBuilder, the one way a Snapshot can exist.
// Other modules' tests include this as "../support/snapshots.h".
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "sp/snapshot_builder.h"

namespace sp::test {

inline TrackId track_id(std::string_view s) {
    auto id = TrackId::parse(s);
    if (!id) throw std::invalid_argument("not a track id: " + std::string(s));
    return *id;
}

// A distinct uid per position, so fixture tracks never collide.
inline TrackUid track_uid(std::size_t index) {
    TrackUid uid;
    for (std::size_t i = 0; i < 8; ++i) uid.u.bytes[i] = static_cast<std::uint8_t>((index + 1) >> (8 * i));
    return uid;
}

// Cells that hold `band` at `db` on the bands_db scale in every frame, spread evenly over the band's cells, and
// silence everywhere else. Two tracks X dB apart in one band then overlap by 10 log10(2 / (10^(X/10) + 1)).
inline CellMatrix band_cells(Band band, double db, std::size_t frames = 4) {
    const int b = static_cast<int>(band);
    int first = 0;
    for (int i = 0; i < b; ++i) first += kCellsInBand[i];
    const auto power = static_cast<float>(std::pow(10.0, db / 10.0) / 2.0 / kCellsInBand[b]);
    std::vector<float> data(frames * kCells, 0.0f);
    for (std::size_t f = 0; f < frames; ++f)
        for (int k = first; k < first + kCellsInBand[b]; ++k) data[f * kCells + k] = power;
    return *CellMatrix::make(frames, std::move(data));
}

// One track as a test wants to see it in a snapshot. Construct with the id, then set what the test needs.
// A constructor instead of designated initializers, because GCC's -Wextra rejects any omitted member.
struct FixtureTrack {
    explicit FixtureTrack(std::string track_id) : id(std::move(track_id)) {}
    std::string id;                    // "trk_" + 6 lowercase hex
    Metrics m{};
    CellMatrix cells = *CellMatrix::make(0, {});   // none, so the track takes no part in masking
    std::uint32_t user_rev = 0;
    AgentLayer layer{};
    Role role = Role::Track;
    std::string name = "Track";
    std::string group;
};

// Arms `spec` on `builder`, reports every track and the master, and returns the snapshot.
// Pass the same builder for each snapshot of a test, so ids advance and old ones evict as in the hub.
inline std::shared_ptr<const Snapshot> build_snapshot(SnapshotBuilder& builder, const Metrics& master,
                                                      const std::vector<FixtureTrack>& tracks,
                                                      const WindowSpec& spec = {}) {
    std::vector<ArmedTrack> armed;
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        const auto& t = tracks[i];
        armed.push_back({track_uid(i), TrackStamp{track_id(t.id), t.user_rev, t.layer}, t.name, t.role, t.group});
    }
    builder.arm(spec, std::move(armed));
    for (std::size_t i = 0; i < tracks.size(); ++i)
        builder.report(TrackWindowResult{spec.id, track_uid(i), tracks[i].m, tracks[i].cells, false});
    auto snapshot = builder.report_master(spec.id, master);
    if (!snapshot) throw std::logic_error("fixture snapshot did not complete");
    return snapshot;
}

} // namespace sp::test
