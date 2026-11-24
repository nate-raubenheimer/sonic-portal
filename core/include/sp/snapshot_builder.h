// SnapshotBuilder: the only code that creates a Snapshot. Hub-side, single-threaded, no clock.
// It collects one window's reports and keeps the last kKept snapshots for lookup by id.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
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
    std::string name;
    Role role = Role::Track;
    std::string group;
};

class SnapshotBuilder {
public:
    static constexpr std::size_t kKept = 8;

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

    std::optional<OpenWindow> open_;
    std::array<std::shared_ptr<const Snapshot>, kKept> kept_{};   // snapshot n lives at slot (n - 1) % kKept
    std::uint64_t next_id_ = 1;
};

} // namespace sp
