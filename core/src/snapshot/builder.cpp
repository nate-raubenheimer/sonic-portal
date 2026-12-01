// Implements SnapshotBuilder from sp/snapshot_builder.h.
#include "sp/snapshot_builder.h"

#include <algorithm>
#include <utility>

namespace sp {

void SnapshotBuilder::arm(const WindowSpec& spec, std::vector<ArmedTrack> tracks) {
    OpenWindow w{spec, {}, std::nullopt};
    w.reporters.reserve(tracks.size());
    for (auto& t : tracks) w.reporters.push_back({std::move(t), std::nullopt});
    open_ = std::move(w);
}

std::shared_ptr<const Snapshot> SnapshotBuilder::report(TrackWindowResult result) {
    if (!open_ || result.window != open_->spec.id) return nullptr;
    auto& rs = open_->reporters;
    auto it = std::find_if(rs.begin(), rs.end(), [&](const Reporter& r) { return r.track.uid == result.track; });
    if (it == rs.end()) return nullptr;
    it->result = std::move(result);
    return complete_if_ready();
}

std::shared_ptr<const Snapshot> SnapshotBuilder::report_master(WindowId window, const Metrics& master) {
    if (!open_ || window != open_->spec.id) return nullptr;
    open_->master = master;
    return complete_if_ready();
}

std::shared_ptr<const Snapshot> SnapshotBuilder::drop(const TrackUid& track) {
    if (!open_) return nullptr;
    std::erase_if(open_->reporters, [&](const Reporter& r) { return r.track.uid == track; });
    return complete_if_ready();
}

void SnapshotBuilder::cancel(WindowId window) {
    if (open_ && open_->spec.id == window) open_.reset();
}

std::shared_ptr<const Snapshot> SnapshotBuilder::find(SnapshotId id) const {
    if (id.v == 0) return nullptr;   // ids start at 1, so 0 names no snapshot
    const auto& s = kept_[(id.v - 1) % kKept];
    return s && s->id() == id ? s : nullptr;
}

std::shared_ptr<const Snapshot> SnapshotBuilder::complete_if_ready() {
    const auto& w = *open_;
    if (!w.master) return nullptr;
    for (const auto& r : w.reporters)
        if (!r.result) return nullptr;

    // Snapshot's constructor is private to this class, so make_shared cannot reach it.
    std::shared_ptr<Snapshot> s(new Snapshot());
    s->id_ = SnapshotId{next_id_++};
    s->window_ = w.spec;
    s->master_ = *w.master;
    s->tracks_.reserve(w.reporters.size());
    s->stamps_.reserve(w.reporters.size());
    std::vector<MaskingTrack> cells;
    std::vector<BandArray<double>> leaf_bands;
    for (const auto& r : w.reporters) {
        s->tracks_.push_back({r.track.stamp.id, r.track.name, r.track.role, r.track.group, r.result->metrics});
        s->stamps_.push_back(r.track.stamp);
        if (!is_leaf(r.track.role)) continue;
        leaf_bands.push_back(r.result->metrics.bands_db);
        // A track with no frames sent no cells, and it would leave the other tracks no shared frame.
        if (r.result->cells.frames() > 0) cells.push_back({r.track.stamp.id, &r.result->cells});
    }
    if (masking_) s->masking_ = masking_alerts(cells);
    s->mix_check_ = mix_check(w.master->bands_db, leaf_bands);
    open_.reset();

    kept_[(s->id_.v - 1) % kKept] = s;
    return s;
}

} // namespace sp
