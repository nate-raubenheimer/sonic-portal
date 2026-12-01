// Builds on step_hub.h for the trial and interruption tests: Rig, a loop in Ready with a two-track
// baseline, and readers for the layers and refusals a trial sends.
#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "step_hub.h"

namespace sp::test {

inline const char* const kGuitar = "trk_0000a1";
inline const char* const kBass = "trk_0000b2";
inline constexpr auto kUpperMid = static_cast<std::size_t>(Band::UpperMid);

// The uid whose short id is `id`, as the hub would see it on the track's connection.
inline TrackUid uid_of(const char* id) {
	TrackUid uid;
	const std::string hex = std::string(id).substr(4);
	for (std::size_t i = 0; i < 3; ++i) uid.u.bytes[i] = static_cast<std::uint8_t>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
	return uid;
}

inline EvLayerAck ack(const char* track, std::uint64_t trial, LayerOp op, bool ok = true) {
	return EvLayerAck{uid_of(track), TrialId{trial}, op, ok};
}

inline EvResolve resolve(std::uint64_t call, EvResolve::Action action, std::optional<std::uint64_t> trial = 1) {
	std::optional<TrialId> id;
	if (trial) id = TrialId{*trial};
	return EvResolve{CallId{call}, action, id};
}

// Guitar's upper mids are 0 dB in the baseline. The verify window sets them, which drives the verdict of
// the usual expectation, cut(): -3 dB meets it, 0 dB misses it, +3 dB goes the wrong way.
inline std::vector<FixtureTrack> mix(double guitar_upper_mid = 0.0, std::uint32_t guitar_user_rev = 0) {
	FixtureTrack guitar{kGuitar}, bass{kBass};
	guitar.name = "Guitar";
	guitar.m.lufs = -18.0;
	guitar.m.tonal_db[kUpperMid] = guitar_upper_mid;
	guitar.user_rev = guitar_user_rev;
	bass.name = "Bass";
	bass.m.lufs = -16.0;
	return {guitar, bass};
}

inline Expectation cut(std::optional<double> target = std::nullopt) {
	return BandExpect{track_id(kGuitar), Band::UpperMid, BandMetric::TonalDb, Direction::Down, target};
}

inline Expectation guitar_lufs_down(double target) {
	return ScalarExpect{track_id(kGuitar), ScalarMetric::Lufs, Direction::Down, target};
}

inline std::vector<Move> both_tracks() {
	return {LevelMove{track_id(kGuitar), DbDelta{-2.0}}, LevelMove{track_id(kBass), DbDelta{1.0}}};
}

// A connected track with the agent on, no user edits and no committed layer.
inline TrackView view(const char* id, std::uint32_t user_rev = 0) {
	return TrackView{track_id(id), true, true, Role::Track, UserParams{}, AgentLayer{}, user_rev};
}

// A loop in Ready with a baseline of mix(), measured over `loops` loops while the host plays `transport`,
// at fake time 5 s.
struct Rig {
	Hub hub;
	std::shared_ptr<const Snapshot> baseline;
	std::vector<TrackView> views{view(kGuitar), view(kBass)};

	explicit Rig(std::int32_t loops = 1, const TransportView& transport = playing()) {
		hub.send(EvTick{Millis{5'000}});
		hub.send(EvTransport{transport});
		hub.send(measure(100, 25'000, loops));
		baseline = hub.snapshot_of(hub.window(), mix());
		hub.send(EvSnapshot{baseline});
		REQUIRE(std::holds_alternative<Ready>(hub.model.state));
	}

	// The EvApply the hub would build: admit() against the baseline Ready holds, or against the Rig's
	// baseline once a trial has taken it.
	EvApply apply(std::uint64_t call, std::vector<Move> moves = both_tracks(), std::vector<Expectation> expect = {cut()},
	              bool dry_run = false, std::int64_t deadline_ms = 25'000) {
		const GuardrailEngine engine{hub.cfg.limits};
		const auto* ready = std::get_if<Ready>(&hub.model.state);
		const auto& held = ready ? ready->baseline : baseline;
		return EvApply{CallId{call}, held->id(), engine.admit(moves, views, *held, hub.model.iterations_used),
		               std::move(expect), "cut the guitar's upper mids", dry_run, Millis{deadline_ms}};
	}

	// sp_apply admitted and every trial layer acked: Settling.
	void settle(std::uint64_t call = 1) {
		hub.send(apply(call));
		REQUIRE(std::holds_alternative<Applying>(hub.model.state));
		const auto id = std::get<Applying>(hub.model.state).trial.id.v;
		hub.send(ack(kGuitar, id, LayerOp::Trial));
		hub.send(ack(kBass, id, LayerOp::Trial));
		REQUIRE(std::holds_alternative<Settling>(hub.model.state));
	}

	const WindowSpec& verify_window() const { return std::get<Settling>(hub.model.state).spec; }

	// The verify window completes with the guitar's upper mids at `upper_mid`.
	std::shared_ptr<const Snapshot> verify(double upper_mid, std::uint32_t guitar_user_rev = 0) {
		auto after = hub.snapshot_of(verify_window(), mix(upper_mid, guitar_user_rev));
		hub.send(EvSnapshot{after});
		return after;
	}

	// The open trial's id, or 0 when the state holds no trial.
	std::uint64_t trial_id() const {
		return std::visit([](const auto& s) -> std::uint64_t {
			if constexpr (requires { s.trial; }) return s.trial.id.v;
			else return 0;
		}, hub.model.state);
	}

	void ack_all(LayerOp op) {
		const auto id = trial_id();
		hub.send(ack(kGuitar, id, op));
		hub.send(ack(kBass, id, op));
	}
};

// One FxSendLayer, reduced to what the tests compare.
struct Sent { std::string track; LayerOp op; std::uint64_t trial; double level; };

inline std::vector<Sent> sent(const std::vector<Effect>& fx) {
	std::vector<Sent> out;
	for (const auto& s : effects<FxSendLayer>(fx)) out.push_back({s.track.str(), s.op, s.trial.v, s.layer.level.v});
	return out;
}

inline bool same(const std::vector<Sent>& a, const std::vector<Sent>& b) {
	if (a.size() != b.size()) return false;
	for (std::size_t i = 0; i < a.size(); ++i)
		if (a[i].track != b[i].track || a[i].op != b[i].op || a[i].trial != b[i].trial || a[i].level != b[i].level) return false;
	return true;
}

inline std::vector<Rejection> refused(const std::vector<Effect>& fx) {
	std::vector<Rejection> out;
	for (const auto& r : effects<FxRefuseCall>(fx)) out.push_back(r.why);
	return out;
}


} // namespace sp::test
