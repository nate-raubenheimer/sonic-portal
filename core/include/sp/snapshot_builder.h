// SnapshotBuilder: the only code that creates a Snapshot. Hub-side, single-threaded, no clock.
// It collects one window's reports and keeps the last kKept snapshots for lookup by id.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "sp/domain.h"
#include "sp/ids.h"
#include "sp/telemetry.h"

namespace sp {

// One track the hub expects to report in a window, as the registry saw it when the window was armed.
struct ArmedTrack {
    TrackUid uid;                      // matched against TrackWindowResult::track
    TrackStamp stamp;                  // id, user_rev and the agent layer playing at arm time
    std::string name;                  // name, role and group are copied into the snapshot's TrackReading
    Role role = Role::Track;
    std::string group;
};

// Masking and mix_check count only leaf tracks. A group or the master carries other tracks' audio, so it would
// count that audio twice. Unknown counts as a leaf, because most hosts state no role and the user may pick none.
constexpr bool is_leaf(Role role) noexcept { return role == Role::Track || role == Role::Unknown; }

// C2 masking, as docs/spikes/05-telemetry-dsp.md defines it. The cells of each band, round(3 log2(hi/lo)).
inline constexpr BandArray<int> kCellsInBand{5, 6, 3, 6, 3, 3, 4};

// One leaf track's cells over the window. Frame t of every track is the same timeline sample.
struct MaskingTrack {
    TrackId id;
    const CellMatrix* cells;           // not owned. Must outlive the call it is passed to.
};

// One pair's C2 overlap in each band, over the frames that every track has:
//   10 log10(2 * sum over frames and the band's cells of min(P_a, P_b) / the same sum of every track's P).
// -infinity in a band that is not within 30 dB of both tracks' loudest band.
struct PairOverlap {
    std::size_t a = 0, b = 0;          // indices into the input, a < b
    BandArray<double> overlap_db{};    // <= 0 dB. 0 for two identical tracks alone in the band.
    BandArray<double> a_minus_b_db{};  // a's band level minus b's
};
std::vector<PairOverlap> c2_overlaps(std::span<const MaskingTrack> tracks);

// Every pair and band at -10 dB or more, graded high from -3, medium from -6 and low from -10. The louder track
// comes first. Strongest first, at most 10.
std::vector<MaskingAlert> masking_alerts(std::span<const MaskingTrack> tracks);

// Per band, the master minus the power sum of the leaf tracks, judged in the bands within 30 dB of the loudest
// band of either. Ok when every judged band is within 1.5 dB. Unknown with no leaf track. -120 dB is silence.
MixCheck mix_check(const BandArray<double>& master_db, std::span<const BandArray<double>> leaves_db);

class SnapshotBuilder {
public:
    static constexpr std::size_t kKept = 8;   // the ring of 8 snapshots in architecture section 2

    // masking false leaves every snapshot's masking alerts empty: the host is not known to line up
    // every track's frames on the same timeline sample, so C2 would compare unaligned frames.
    explicit SnapshotBuilder(bool masking = true) : masking_(masking) {}

    // Opens a window. It completes when the master and every armed track have reported.
    // Replaces any open window and drops its reports.
    void arm(const WindowSpec& spec, std::vector<ArmedTrack> tracks);

    // Each returns the new snapshot when it completes the open window, otherwise null.
    // A report for another window, or from a track that is not armed, is ignored.
    // A second report from the same reporter replaces the first.
    std::shared_ptr<const Snapshot> report(TrackWindowResult result);
    std::shared_ptr<const Snapshot> report_master(WindowId window, const Metrics& master);

    // Leaves a track out of the open window: its link was lost, or its transport did not run with the hub's.
    std::shared_ptr<const Snapshot> drop(const TrackUid& track);

    // Closes the open window without a snapshot, if it is `window`.
    void cancel(WindowId window);

    // Null when no snapshot has this id, or it has been evicted.
    std::shared_ptr<const Snapshot> find(SnapshotId id) const;

private:
    struct Reporter {
        ArmedTrack track;
        std::optional<TrackWindowResult> result;
    };
    struct OpenWindow {
        WindowSpec spec;
        std::vector<Reporter> reporters;   // in arm order, which is the snapshot's track order
        std::optional<Metrics> master;
    };

    std::shared_ptr<const Snapshot> complete_if_ready();

    bool masking_;
    std::optional<OpenWindow> open_;
    std::array<std::shared_ptr<const Snapshot>, kKept> kept_{};   // snapshot n lives at slot (n - 1) % kKept
    std::uint64_t next_id_ = 1;
};

} // namespace sp
