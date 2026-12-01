// Implements verify() and within_deadband() from sp/loop.h: the verdict and blocking collateral of
// architecture section 7 (P13).
#include <algorithm>
#include <cmath>
#include <format>
#include "sp/loop.h"

namespace sp {
namespace {

// Masking alerts start at this C2 overlap (spike 05), so a pair missing from a list that is not full
// overlaps less than this.
constexpr double kNoAlertOverlapDb = -10.0;

// What a collateral item does to the verdict. Ordered, so the worst item wins.
enum class Weight : std::uint8_t { Note, Regresses, Invalidates };

// How one expectation did. WrongWay means it moved at least min_move against its direction.
enum class Outcome : std::uint8_t { Met, NotMet, WrongWay };

const TrackReading* find_track(const Snapshot& s, const TrackId& id) {
	const auto& ts = s.tracks();
	const auto it = std::find_if(ts.begin(), ts.end(), [&](const TrackReading& t) { return t.id == id; });
	return it == ts.end() ? nullptr : &*it;
}

const TrackStamp* find_stamp(const Snapshot& s, const TrackId& id) {
	const auto& ss = s.stamps();
	const auto it = std::find_if(ss.begin(), ss.end(), [&](const TrackStamp& t) { return t.id == id; });
	return it == ss.end() ? nullptr : &*it;
}

// The track's name for a message, or its id when the snapshot lacks the track.
std::string name_of(const Snapshot& s, const TrackId& id) {
	const auto* t = find_track(s, id);
	return t ? t->name : id.str();
}

bool same_pair(const std::array<TrackId, 2>& p, const TrackId& a, const TrackId& b) {
	return (p[0] == a && p[1] == b) || (p[0] == b && p[1] == a);
}

// Each read() gives one Expectation kind's metric in snapshot s, or nullopt when the track did not
// report or the value is unknown.
std::optional<double> read(const Snapshot& s, const BandExpect& e) {
	const auto* t = find_track(s, e.track);
	if (!t) return std::nullopt;
	const auto& bands = e.metric == BandMetric::TonalDb ? t->m.tonal_db : t->m.bands_db;
	return bands[static_cast<std::size_t>(e.band)];
}

std::optional<double> read(const Snapshot& s, const ScalarExpect& e) {
	const auto* t = find_track(s, e.track);
	if (!t) return std::nullopt;
	switch (e.metric) {
		case ScalarMetric::Lufs: return t->m.lufs;
		case ScalarMetric::StereoWidthDb: return t->m.stereo_width_db;
		case ScalarMetric::BalanceDb: return t->m.balance_db;
		case ScalarMetric::CrestFactorDb: return t->m.crest_factor_db;
		case ScalarMetric::PhaseCorrelation: return t->m.phase_correlation;
	}
	return std::nullopt;
}

std::optional<double> read(const Snapshot& s, const OverlapExpect& e) {
	for (const auto& alert : s.masking())
		if (alert.band == e.band && same_pair(alert.tracks, e.a, e.b)) return alert.overlap_db;
	if (s.masking().size() >= kMaxMaskingAlerts) return std::nullopt;   // pushed out by stronger pairs
	return kNoAlertOverlapDb;
}

Outcome judge(const Expectation& e, double before, double after, double min_move) {
	return std::visit([&](const auto& x) {
		const double moved = x.dir == Direction::Up ? after - before : before - after;
		if (moved <= -min_move) return Outcome::WrongWay;
		if (moved < min_move) return Outcome::NotMet;
		if constexpr (requires { x.target; }) {
			if (x.target && std::abs(after - *x.target) >= std::abs(before - *x.target)) return Outcome::NotMet;
		}
		return Outcome::Met;
	}, e);
}

// Appends every metric of one track that moved by at least min_move, in the metric's own unit.
void add_changes(std::vector<MetricChange>& out, const TrackId& id, const Metrics& b, const Metrics& a, double min_move) {
	const auto add = [&](const char* metric, std::optional<Band> band, double before, double after) {
		if (std::abs(after - before) >= min_move) out.push_back({id, metric, band, before, after});
	};
	add("lufs", std::nullopt, b.lufs, a.lufs);
	add("true_peak_db", std::nullopt, b.true_peak_db, a.true_peak_db);
	add("crest_factor_db", std::nullopt, b.crest_factor_db, a.crest_factor_db);
	if (b.phase_correlation && a.phase_correlation)
		add("phase_correlation", std::nullopt, *b.phase_correlation, *a.phase_correlation);
	add("stereo_width_db", std::nullopt, b.stereo_width_db, a.stereo_width_db);
	add("balance_db", std::nullopt, b.balance_db, a.balance_db);
	for (int i = 0; i < kBands; ++i) add("bands_db", static_cast<Band>(i), b.bands_db[i], a.bands_db[i]);
	for (int i = 0; i < kBands; ++i) add("tonal_db", static_cast<Band>(i), b.tonal_db[i], a.tonal_db[i]);
}

// The largest per-band mix_check shift that the moved tracks cannot account for. Scaling one track's band
// by d dB moves both the master and the leaf sum by between 0 and d dB, so it shifts mix_check by at most |d|.
double unexplained_mix_shift(const Snapshot& before, const Snapshot& after) {
	double worst = 0.0;
	for (int b = 0; b < kBands; ++b) {
		double explained = 0.0;
		for (const auto& stamp : after.stamps()) {
			const auto* old = find_stamp(before, stamp.id);
			const auto* tb = find_track(before, stamp.id);
			const auto* ta = find_track(after, stamp.id);
			if (old && old->layer != stamp.layer && tb && ta) explained += std::abs(ta->m.bands_db[b] - tb->m.bands_db[b]);
		}
		const double shift = std::abs(after.mix_check().diff_db[b] - before.mix_check().diff_db[b]);
		worst = std::max(worst, shift - explained);
	}
	return worst;
}

// mix_check sums the tracks that reported, so two windows compare only when the same tracks reported in both.
// A lost track is track_lost, not a moved fader.
bool same_tracks(const Snapshot& before, const Snapshot& after) {
	return before.tracks().size() == after.tracks().size() &&
	       std::all_of(before.tracks().begin(), before.tracks().end(), [&](const TrackReading& t) { return find_track(after, t.id) != nullptr; });
}

} // namespace

VerifyReport verify(const Trial& trial, const Snapshot& after, const Limits& limits) {
	const Snapshot& before = *trial.baseline;
	const double min_move = limits.min_improvement_db;
	VerifyReport r;
	r.trial = trial.id;
	r.baseline = before.id();
	r.after = after.id();

	// A trial with no expectation is never Improved. The verdict needs a stated intent.
	bool all_met = !trial.expect.empty(), wrong_way = false;
	for (std::size_t i = 0; i < trial.expect.size(); ++i) {
		const auto& e = trial.expect[i];
		const auto b = std::visit([&](const auto& x) { return read(before, x); }, e);
		const auto a = std::visit([&](const auto& x) { return read(after, x); }, e);
		// An unreadable metric is NotMet, never WrongWay. A missing track is track_lost collateral below.
		const Outcome o = b && a ? judge(e, *b, *a, min_move) : Outcome::NotMet;
		r.expectations.push_back({i, b.value_or(0.0), a.value_or(0.0), o == Outcome::Met});
		all_met = all_met && o == Outcome::Met;
		wrong_way = wrong_way || o == Outcome::WrongWay;
	}

	Weight worst = Weight::Note;
	const auto note = [&](Weight w, const char* code, std::string message, std::optional<TrackId> track = std::nullopt) {
		r.collateral.push_back({code, w != Weight::Note, std::move(message), std::move(track)});
		worst = std::max(worst, w);
	};

	// Above the ceiling and rising blocks once the rise passes min_move. A smaller rise is a note.
	const double peak = after.master().true_peak_db, peak_rise = peak - before.master().true_peak_db;
	if (peak > limits.true_peak_ceiling_db && peak_rise > 0.0)
		note(peak_rise > min_move ? Weight::Regresses : Weight::Note, "true_peak",
		     std::format("Master true peak rose {:.1f} dB to {:.1f} dBTP, above the {:.1f} dBTP ceiling.",
		                 peak_rise, peak, limits.true_peak_ceiling_db));

	const auto phase_drop = [&](const Metrics& b, const Metrics& a) {
		return b.phase_correlation && a.phase_correlation ? *b.phase_correlation - *a.phase_correlation : 0.0;
	};
	if (const double d = phase_drop(before.master(), after.master()); d > limits.phase_drop_block)
		note(Weight::Regresses, "phase_drop", std::format("Master phase correlation fell {:.2f}.", d));

	for (const auto& tb : before.tracks()) {
		const auto* ta = find_track(after, tb.id);
		if (!ta) {
			note(Weight::Regresses, "track_lost", std::format("{} did not report in the verify window.", tb.name), tb.id);
			continue;
		}
		if (const double d = phase_drop(tb.m, ta->m); d > limits.phase_drop_block)
			note(Weight::Regresses, "phase_drop", std::format("{} phase correlation fell {:.2f}.", tb.name, d), tb.id);
		add_changes(r.changes, tb.id, tb.m, ta->m, min_move);
	}

	// Only a high alert that was not high in the baseline blocks. One that was already high is not the move's doing.
	for (const auto& alert : after.masking()) {
		if (alert.severity != Severity::High) continue;
		const bool was_high = std::any_of(before.masking().begin(), before.masking().end(), [&](const MaskingAlert& m) {
			return m.severity == Severity::High && m.band == alert.band && same_pair(m.tracks, alert.tracks[0], alert.tracks[1]);
		});
		if (!was_high)
			note(Weight::Regresses, "new_masking",
			     std::format("New high masking alert: {} masks {} in {}.", name_of(after, alert.tracks[0]),
			                 name_of(after, alert.tracks[1]), kBandNames[static_cast<std::size_t>(alert.band)]),
			     alert.tracks[0]);
	}

	// A hand edit changed the sound between the windows, so the difference is not the agent's move alone.
	for (const auto& stamp : after.stamps())
		if (const auto* old = find_stamp(before, stamp.id); old && old->user_rev != stamp.user_rev)
			note(Weight::Invalidates, "user_edit",
			     std::format("{} was edited by hand between the baseline and verify windows.", name_of(after, stamp.id)),
			     stamp.id);

	// Architecture section 7, "Fader moved mid-trial". It compares only when both windows have a mix_check.
	if (before.mix_check().status != MixCheckStatus::Unknown && after.mix_check().status != MixCheckStatus::Unknown &&
	    same_tracks(before, after))
		if (const double shift = unexplained_mix_shift(before, after); shift > limits.mix_check_suspect_db)
			note(Weight::Invalidates, "mix_check_changed",
			     std::format("The master moved {:.1f} dB against the tracks with no track move to explain it. "
			                 "A DAW fader probably moved mid-trial.", shift));

	if (worst == Weight::Invalidates) r.verdict = Verdict::Invalid;
	else if (worst == Weight::Regresses || wrong_way) r.verdict = Verdict::Regressed;
	else if (all_met) r.verdict = Verdict::Improved;
	else r.verdict = Verdict::Neutral;
	return r;
}

bool within_deadband(const Expectation& e, const Snapshot& baseline, const Limits& limits) {
	return std::visit([&](const auto& x) {
		if constexpr (requires { x.target; }) {
			const auto now = read(baseline, x);
			return x.target && now && std::abs(*now - *x.target) <= limits.deadband_db;
		}
		return false;
	}, e);
}

} // namespace sp
