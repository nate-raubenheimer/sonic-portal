// The hub's side of step() for scripted tests: transports, a Hub that holds the model and feeds events
// with a fake clock (EvTick carries the time), and readers for the effects and the model. Used by
// step_measure_test.cpp and, through step_rig.h, by the trial and interruption tests.
#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include "../support/snapshots.h"
#include "sp/loop.h"

namespace sp::test {

// One loop of 4 bars in 4/4 at 120 bpm and 48 kHz: 8 s.
inline constexpr std::int64_t kLoopSamples = 384'000;

inline TransportView stopped() { return TransportView{}; }

inline TransportView playing(std::int64_t position = 0, std::uint64_t jump_epoch = 0) {
	TransportView t;
	t.playing = true;
	t.position = {position};
	t.loop = *LoopRange::make({0}, {kLoopSamples});
	t.jump_epoch = jump_epoch;
	return t;
}

// The host plays with its loop switch off, so the playhead runs on past any loop points.
inline TransportView loop_off(std::int64_t position = 0) {
	TransportView t = playing(position);
	t.loop = LoopOff{};
	return t;
}

// The host plays and reports nothing about a loop.
inline TransportView no_loop_info(std::int64_t position = 0) {
	TransportView t = playing(position);
	t.loop = LoopUnknown{};
	return t;
}

inline EvMeasure measure(std::uint64_t call, std::int64_t deadline_ms = 25'000,
                         std::optional<std::int32_t> loops = std::nullopt, bool fresh = false) {
	return EvMeasure{CallId{call}, loops, fresh, Millis{deadline_ms}};
}

// Holds the model, feeds events, keeps the effects of the last one.
struct Hub {
	LoopConfig cfg{};
	LoopModel model{};
	std::vector<Effect> fx;
	SnapshotBuilder builder;

	void send(const Event& ev) {
		auto t = step(model, ev, cfg);
		model = std::move(t.next);
		fx = std::move(t.effects);
	}

	const WindowSpec& window() const { return std::get<MeasuringBaseline>(model.state).spec; }

	// A complete snapshot of `spec`, with the master at default Metrics.
	std::shared_ptr<const Snapshot> snapshot_of(const WindowSpec& spec,
	                                            const std::vector<FixtureTrack>& tracks = {FixtureTrack{"trk_0000a1"}}) {
		return build_snapshot(builder, Metrics{}, tracks, spec);
	}
};

template <class T> std::vector<T> effects(const std::vector<Effect>& fx) {
	std::vector<T> out;
	for (const auto& e : fx)
		if (const auto* x = std::get_if<T>(&e)) out.push_back(*x);
	return out;
}

inline std::vector<std::uint64_t> completed(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& c : effects<FxCompleteCall>(fx)) ids.push_back(c.call.v);
	return ids;
}

inline std::vector<std::uint64_t> armed(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& a : effects<FxArmWindow>(fx)) ids.push_back(a.spec.id.v);
	return ids;
}

inline std::vector<std::uint64_t> cancelled(const std::vector<Effect>& fx) {
	std::vector<std::uint64_t> ids;
	for (const auto& c : effects<FxCancelWindow>(fx)) ids.push_back(c.id.v);
	return ids;
}

inline std::vector<std::uint64_t> parked(const LoopModel& m) {
	std::vector<std::uint64_t> ids;
	for (const auto& p : m.parked) ids.push_back(p.call.v);
	return ids;
}

// Everything a reply or the next event can observe in the model, so two models compare as text.
inline std::string describe(const LoopModel& m) {
	std::ostringstream o;
	o << "phase " << static_cast<int>(phase_of(m.state)) << " next_window " << m.next_window << " next_trial "
	  << m.next_trial << " iterations " << m.iterations_used << " now " << m.now.v;
	o << " transport " << m.transport.playing << '/' << m.transport.loop.index() << '/' << m.transport.position.v << '/'
	  << m.transport.jump_epoch;
	for (const auto& p : m.parked) o << " parked " << p.call.v << '@' << p.deadline.v;
	const auto trial = [&](const Trial& t) { o << " trial " << t.id.v << " baseline " << t.baseline->id().v; };
	const auto awaiting = [&](const std::vector<TrackId>& ids, Millis deadline) {
		for (const auto& id : ids) o << " awaiting " << id.str();
		o << " deadline " << deadline.v;
	};
	if (const auto* w = std::get_if<WaitingForPlayback>(&m.state)) {
		o << " reason " << static_cast<int>(w->reason) << " loops " << w->loops.value_or(0);
		if (w->resume_verify) trial(*w->resume_verify);
	}
	if (const auto* b = std::get_if<MeasuringBaseline>(&m.state))
		o << " window " << b->spec.id.v << '/' << b->spec.start.v << '/' << b->spec.length_samples
		  << " progress " << b->progress.window.v << '/' << b->progress.samples_done;
	if (const auto* r = std::get_if<Ready>(&m.state)) o << " baseline " << r->baseline->id().v;
	if (const auto* a = std::get_if<Applying>(&m.state)) {
		trial(a->trial);
		awaiting(a->awaiting, a->deadline);
	}
	if (const auto* s = std::get_if<Settling>(&m.state)) {
		trial(s->trial);
		o << " window " << s->spec.id.v << '/' << s->spec.start.v << '/' << s->spec.length_samples << " progress "
		  << s->progress.window.v << '/' << s->progress.samples_done;
	}
	if (const auto* d = std::get_if<AwaitingDecision>(&m.state)) {
		trial(d->trial);
		o << " after " << d->after->id().v << " lease " << d->lease_expires.v;
	}
	if (const auto* c = std::get_if<Committing>(&m.state)) {
		trial(c->trial);
		awaiting(c->awaiting, c->deadline);
	}
	if (const auto* r = std::get_if<RollingBack>(&m.state)) {
		trial(r->trial);
		awaiting(r->awaiting, r->deadline);
		o << " cause " << static_cast<int>(r->cause);
	}
	if (const auto* p = std::get_if<Paused>(&m.state))
		o << " paused " << static_cast<int>(p->reason) << '/' << (p->baseline ? p->baseline->id().v : 0);
	if (m.last_trial) o << " last_trial " << m.last_trial->id.v << '/' << static_cast<int>(m.last_trial->outcome);
	return o.str();
}

} // namespace sp::test
