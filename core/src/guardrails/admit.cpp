// Implements GuardrailEngine::admit from sp/guardrails.h. The refusal order and clamp rules are the ones
// the admit() comment there lists.
#include <algorithm>
#include <cmath>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include "sp/guardrails.h"

namespace sp {
namespace {

// Every agent-movable control on a track has a slot: level, pan, width, then gain, freq and q per band.
enum Slot : int { kLevel, kPan, kWidth, kEqFirst };
constexpr int eq_slot(BandIndex b, int part) { return kEqFirst + 3 * static_cast<int>(b.slot()) + part; }

double& offset(AgentLayer& l, int slot) {
    switch (slot) {
    case kLevel: return l.level.v;
    case kPan:   return l.pan.v;
    case kWidth: return l.width.v;
    }
    EqOffset& e = l.eq[static_cast<std::size_t>((slot - kEqFirst) / 3)];
    switch ((slot - kEqFirst) % 3) {
    case 0:  return e.gain.v;
    case 1:  return e.freq.v;
    default: return e.q.v;
    }
}

const DeltaRange& range(const TrackReach& r, int slot) {
    switch (slot) {
    case kLevel: return r.level_db;
    case kPan:   return r.pan;
    case kWidth: return r.width_db;
    }
    const EqReach& e = r.eq[static_cast<std::size_t>((slot - kEqFirst) / 3)];
    switch ((slot - kEqFirst) % 3) {
    case 0:  return e.gain_db;
    case 1:  return e.freq_oct;
    default: return e.q_log2;
    }
}

const ControlLimit& limit(const Limits& l, int slot) {
    switch (slot) {
    case kLevel: return l.level_db;
    case kPan:   return l.pan;
    case kWidth: return l.width_db;
    }
    switch ((slot - kEqFirst) % 3) {
    case 0:  return l.eq_gain_db;
    case 1:  return l.eq_freq_oct;
    default: return l.eq_q_log2;
    }
}

// One control a move asks to change, and by how much.
struct Ask { int slot; double delta; };

const TrackId& target(const Move& m) {
    return std::visit([](const auto& v) -> const TrackId& {
        if constexpr (std::is_same_v<std::decay_t<decltype(v)>, EqMove>) return v.track();
        else return v.track;
    }, m);
}

std::vector<Ask> asks(const Move& m) {
    struct Visit {
        std::vector<Ask> operator()(const LevelMove& v) const { return {{kLevel, v.delta.v}}; }
        std::vector<Ask> operator()(const PanMove& v) const { return {{kPan, v.delta.v}}; }
        std::vector<Ask> operator()(const WidthMove& v) const { return {{kWidth, v.delta.v}}; }
        std::vector<Ask> operator()(const EqMove& v) const {
            std::vector<Ask> out;
            if (v.gain()) out.push_back({eq_slot(v.band(), 0), v.gain()->v});
            if (v.freq()) out.push_back({eq_slot(v.band(), 1), v.freq()->v});
            if (v.q()) out.push_back({eq_slot(v.band(), 2), v.q()->v});
            return out;
        }
    };
    return std::visit(Visit{}, m);
}

// The same move with each asked delta replaced by its clamped value, in asks() order.
Move with_deltas(const Move& m, const std::vector<double>& d) {
    struct Visit {
        const std::vector<double>& d;
        Move operator()(const LevelMove& v) const { return LevelMove{v.track, DbDelta{d[0]}}; }
        Move operator()(const PanMove& v) const { return PanMove{v.track, PanDelta{d[0]}}; }
        Move operator()(const WidthMove& v) const { return WidthMove{v.track, DbDelta{d[0]}}; }
        Move operator()(const EqMove& v) const {
            std::size_t i = 0;
            auto next = [&](const auto& asked) {
                using D = typename std::decay_t<decltype(asked)>::value_type;
                return asked ? std::optional<D>{D{d[i++]}} : std::nullopt;
            };
            auto gain = next(v.gain());
            auto freq = next(v.freq());
            auto q = next(v.q());
            return *EqMove::make(v.track(), v.band(), gain, freq, q);
        }
    };
    return std::visit(Visit{d}, m);
}

const TrackView* find_view(const std::vector<TrackView>& tracks, const TrackId& id) {
    auto it = std::find_if(tracks.begin(), tracks.end(), [&](const TrackView& t) { return t.id == id; });
    return it == tracks.end() ? nullptr : &*it;
}

// The per-track refusal that applies to every move on the track, if any.
std::optional<Rejection> track_refusal(const TrackView* v) {
    if (!v) return Rejection::UnknownTrack;
    if (v->role == Role::Master) return Rejection::TrackIsMaster;
    if (!v->connected) return Rejection::TrackDisconnected;
    if (!v->agent_enabled) return Rejection::AgentDisabledOnTrack;
    if (v->user.bypass) return Rejection::TrackBypassed;
    return std::nullopt;
}

bool stale(const TrackView& v, const Snapshot& based_on) {
    const auto& stamps = based_on.stamps();
    auto it = std::find_if(stamps.begin(), stamps.end(), [&](const TrackStamp& s) { return s.id == v.id; });
    return it == stamps.end() || it->user_rev != v.user_rev || it->layer != v.committed;
}

const BandArray<double>& tonal_db(const Snapshot& s, const TrackId& id) {
    // Present for every track admit plans for: a track with no stamp is refused as StaleSnapshot, and the
    // snapshot builder writes one reading per stamp.
    return std::find_if(s.tracks().begin(), s.tracks().end(), [&](const TrackReading& r) { return r.id == id; })
        ->m.tonal_db;
}

} // namespace

BatchResult GuardrailEngine::admit(const std::vector<Move>& moves, const std::vector<TrackView>& tracks,
                                   const Snapshot& based_on, int applies_used_this_pass) const {
    BatchResult out;
    auto refuse_all = [&out](Rejection why) {
        out.refused_all = why;
        return out;
    };

    std::vector<TrackId> targets;
    for (const Move& m : moves)
        if (std::find(targets.begin(), targets.end(), target(m)) == targets.end()) targets.push_back(target(m));

    if (applies_used_this_pass >= std::min(limits_.iteration_cap, Limits::iteration_cap_ceiling))
        return refuse_all(Rejection::IterationCapReached);
    if (moves.size() > static_cast<std::size_t>(limits_.max_moves_per_apply)) return refuse_all(Rejection::TooManyMoves);
    if (targets.size() > static_cast<std::size_t>(limits_.max_tracks_per_apply))
        return refuse_all(Rejection::TooManyTracks);
    for (const TrackId& id : targets) {
        const TrackView* v = find_view(tracks, id);
        if (!track_refusal(v) && stale(*v, based_on)) return refuse_all(Rejection::StaleSnapshot);
    }

    struct Pending { const TrackView* view; AgentLayer layer; };
    std::vector<Pending> pending;                 // touched tracks, in the order their first move was admitted
    std::vector<std::pair<TrackId, int>> named;   // every control an earlier move named

    for (std::size_t i = 0; i < moves.size(); ++i) {
        const Move& m = moves[i];
        const TrackId& id = target(m);
        const std::vector<Ask> asked = asks(m);
        auto refuse = [&](Rejection why) { out.refused.push_back({i, why}); };

        const bool duplicate = std::any_of(asked.begin(), asked.end(), [&](const Ask& a) {
            return std::find(named.begin(), named.end(), std::pair{id, a.slot}) != named.end();
        });
        for (const Ask& a : asked) named.emplace_back(id, a.slot);

        if (std::any_of(asked.begin(), asked.end(), [](const Ask& a) { return !std::isfinite(a.delta); })) {
            refuse(Rejection::NonFinite);
            continue;
        }
        const TrackView* view = find_view(tracks, id);
        if (auto why = track_refusal(view)) {
            refuse(*why);
            continue;
        }
        if (duplicate) {
            refuse(Rejection::DuplicateControl);
            continue;
        }

        const TrackReach reach_now = reach(view->user, view->committed);
        std::vector<double> applied;
        ClampReason clamp = ClampReason::None;
        std::optional<Rejection> too_small;
        for (const Ask& a : asked) {
            const DeltaRange& r = range(reach_now, a.slot);
            const double d = r.clamp(a.delta);
            const ClampReason why = a.delta > r.hi() ? r.hi_why() : (a.delta < r.lo() ? r.lo_why() : ClampReason::None);
            if (!too_small && std::abs(d) < limit(limits_, a.slot).min_move)
                too_small = why == ClampReason::None ? Rejection::BelowMinMove : Rejection::AtLimit;
            clamp = std::max(clamp, why);
            applied.push_back(d);
        }
        if (too_small) {
            refuse(*too_small);
            continue;
        }

        auto p = std::find_if(pending.begin(), pending.end(), [&](const Pending& t) { return t.view == view; });
        if (p == pending.end()) p = pending.insert(pending.end(), Pending{view, view->committed});
        for (std::size_t k = 0; k < asked.size(); ++k) offset(p->layer, asked[k].slot) += applied[k];
        out.admitted.push_back(Admitted{m, with_deltas(m, applied), clamp});
    }

    for (Pending& p : pending) {
        p.layer.makeup = predict_makeup(p.layer, p.view->committed, p.view->user, tonal_db(based_on, p.view->id));
        out.plans.push_back(TrackPlan{p.view->id, p.layer});
    }
    return out;
}

} // namespace sp
