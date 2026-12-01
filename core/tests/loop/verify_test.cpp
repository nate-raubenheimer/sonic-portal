// verify() and disposition() (sp/loop.h) against architecture section 7: one test per verdict and per
// collateral code. Added with P13, issue #23. The full-list overlap test covers issue #95. Snapshots
// come from core/tests/support/, which fills masking alerts from fixture cells and mix_check from the
// master's and tracks' bands_db.
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "../support/snapshots.h"
#include "sp/loop.h"

using namespace sp;

namespace {

const char* const kMoved = "trk_0000a1";
const char* const kOther = "trk_0000b2";

Metrics master_metrics() {
	Metrics m;
	m.lufs = -14.0;
	m.true_peak_db = -3.0;
	m.phase_correlation = 0.8;
	return m;
}

std::vector<test::FixtureTrack> two_tracks() {
	test::FixtureTrack moved{kMoved}, other{kOther};
	moved.name = "Guitar";
	moved.m.lufs = -18.0;
	moved.m.phase_correlation = 0.7;
	other.name = "Bass";
	other.m.lufs = -16.0;
	other.m.phase_correlation = 0.9;
	return {moved, other};
}

// A baseline and a verify snapshot from one builder, with the moved track's level and EQ changed in the
// verify window as a trial would.
struct Pair {
	SnapshotBuilder builder;
	Metrics master_before = master_metrics(), master_after = master_metrics();
	std::vector<test::FixtureTrack> before = two_tracks(), after = two_tracks();

	Pair() { after[0].layer.level = DbDelta{-2.0}; }

	VerifyReport verify(std::vector<Expectation> expect) {
		Trial t;
		t.id = TrialId{7};
		t.expect = std::move(expect);
		t.baseline = test::build_snapshot(builder, master_before, before, WindowSpec{WindowId{1}});
		baseline_id = t.baseline->id();
		const auto snap = test::build_snapshot(builder, master_after, after, WindowSpec{WindowId{2}});
		after_id = snap->id();
		return sp::verify(t, *snap, Limits{});
	}

	SnapshotId baseline_id{}, after_id{};
};

BandExpect cut(Band band, std::optional<double> target = std::nullopt) {
	return {test::track_id(kMoved), band, BandMetric::TonalDb, Direction::Down, target};
}

ScalarExpect lufs_up(const char* track, std::optional<double> target = std::nullopt) {
	return {test::track_id(track), ScalarMetric::Lufs, Direction::Up, target};
}

constexpr auto kUpperMid = static_cast<std::size_t>(Band::UpperMid);

// Moved track: upper mids cut 3 dB, which meets cut(Band::UpperMid).
Pair improved_pair() {
	Pair p;
	p.after[0].m.tonal_db[kUpperMid] = -3.0;
	return p;
}

const Collateral* find(const VerifyReport& r, const std::string& code) {
	const auto it = std::find_if(r.collateral.begin(), r.collateral.end(), [&](const Collateral& c) { return c.code == code; });
	return it == r.collateral.end() ? nullptr : &*it;
}

} // namespace

TEST_CASE("improved: every expectation met and no collateral, so the trial commits") {
	auto p = improved_pair();
	const auto r = p.verify({cut(Band::UpperMid)});

	CHECK(r.verdict == Verdict::Improved);
	CHECK(disposition(r.verdict) == Disposition::Commit);
	CHECK(r.trial == TrialId{7});
	CHECK(r.baseline == p.baseline_id);
	CHECK(r.after == p.after_id);
	REQUIRE(r.expectations.size() == 1);
	CHECK(r.expectations[0].index == 0);
	CHECK(r.expectations[0].before == 0.0);
	CHECK(r.expectations[0].after == -3.0);
	CHECK(r.expectations[0].met);
	CHECK(r.collateral.empty());
}

TEST_CASE("an expectation is met at 0.5 dB in the right direction, and not below it") {
	Pair met;
	met.after[0].m.tonal_db[kUpperMid] = -0.5;
	CHECK(met.verify({cut(Band::UpperMid)}).verdict == Verdict::Improved);

	Pair short_of_it;
	short_of_it.after[0].m.tonal_db[kUpperMid] = -0.25;
	const auto r = short_of_it.verify({cut(Band::UpperMid)});
	CHECK_FALSE(r.expectations[0].met);
	CHECK(r.verdict == Verdict::Neutral);
}

TEST_CASE("neutral: none regressed and some not met, so the agent decides") {
	auto p = improved_pair();
	p.after[1].m.lufs = -15.8;   // up 0.2 dB, short of the 0.5 dB a met expectation needs
	const auto r = p.verify({cut(Band::UpperMid), lufs_up(kOther)});

	CHECK(r.expectations[0].met);
	CHECK_FALSE(r.expectations[1].met);
	CHECK(r.expectations[1].index == 1);
	CHECK(r.verdict == Verdict::Neutral);
	CHECK(disposition(r.verdict) == Disposition::AskAgent);
}

TEST_CASE("regressed: an expectation moved the wrong way by 0.5 dB, so the trial rolls back") {
	auto p = improved_pair();
	p.after[1].m.lufs = -16.5;
	const auto r = p.verify({cut(Band::UpperMid), lufs_up(kOther)});

	CHECK_FALSE(r.expectations[1].met);
	CHECK(r.verdict == Verdict::Regressed);
	CHECK(disposition(r.verdict) == Disposition::Rollback);
	CHECK(r.collateral.empty());
}

TEST_CASE("a wrong-way move under 0.5 dB is not a regression") {
	auto p = improved_pair();
	p.after[1].m.lufs = -16.25;
	CHECK(p.verify({cut(Band::UpperMid), lufs_up(kOther)}).verdict == Verdict::Neutral);
}

TEST_CASE("a target is met only when the metric ends closer to it") {
	auto closer = improved_pair();
	CHECK(closer.verify({cut(Band::UpperMid, -2.5)}).verdict == Verdict::Improved);

	auto overshot = improved_pair();   // 0 -> -3 against a target of -1: further away than it started
	const auto r = overshot.verify({cut(Band::UpperMid, -1.0)});
	CHECK_FALSE(r.expectations[0].met);
	CHECK(r.verdict == Verdict::Neutral);
}

TEST_CASE("each expectation kind reads its own metric") {
	SECTION("bands_db") {
		Pair p;
		p.after[0].m.bands_db[kUpperMid] = -1.0;
		const auto r = p.verify({BandExpect{test::track_id(kMoved), Band::UpperMid, BandMetric::BandsDb, Direction::Down, std::nullopt}});
		CHECK(r.expectations[0].after == -1.0);
		CHECK(r.verdict == Verdict::Improved);
	}
	SECTION("stereo width, balance and crest factor") {
		Pair p;
		p.after[0].m.stereo_width_db = 1.0;
		p.after[0].m.balance_db = -1.0;
		p.after[0].m.crest_factor_db = 1.0;
		const TrackId t = test::track_id(kMoved);
		const auto r = p.verify({ScalarExpect{t, ScalarMetric::StereoWidthDb, Direction::Up, std::nullopt},
		                         ScalarExpect{t, ScalarMetric::BalanceDb, Direction::Down, std::nullopt},
		                         ScalarExpect{t, ScalarMetric::CrestFactorDb, Direction::Up, std::nullopt}});
		CHECK(r.verdict == Verdict::Improved);
	}
	SECTION("phase correlation, and a silent channel that leaves it unmeasured") {
		Pair p;
		p.after[0].m.phase_correlation = 1.2;
		const ScalarExpect e{test::track_id(kMoved), ScalarMetric::PhaseCorrelation, Direction::Up, std::nullopt};
		CHECK(p.verify({e}).verdict == Verdict::Improved);

		Pair silent;
		silent.after[0].m.phase_correlation.reset();
		const auto r = silent.verify({e});
		CHECK_FALSE(r.expectations[0].met);
		CHECK(r.verdict == Verdict::Neutral);
	}
	SECTION("overlap_db with no alert on either side reads the weakest alert level, so it is not met") {
		Pair p;
		const auto r = p.verify({OverlapExpect{test::track_id(kMoved), test::track_id(kOther), Band::UpperMid}});
		CHECK(r.expectations[0].before == -10.0);
		CHECK(r.expectations[0].after == -10.0);
		CHECK(r.verdict == Verdict::Neutral);
	}
}

TEST_CASE("true_peak: above -1 dBTP and up more than 0.5 dB turns improved into regressed") {
	auto p = improved_pair();
	p.master_after.true_peak_db = -0.4;
	const auto r = p.verify({cut(Band::UpperMid)});

	const auto* c = find(r, "true_peak");
	REQUIRE(c);
	CHECK(c->blocks);
	CHECK_FALSE(c->track);
	CHECK(r.verdict == Verdict::Regressed);
}

TEST_CASE("true_peak does not block under the ceiling, or above it with a rise of 0.5 dB or less") {
	auto under = improved_pair();
	under.master_after.true_peak_db = -1.5;   // up 1.5 dB, still under -1 dBTP
	const auto ru = under.verify({cut(Band::UpperMid)});
	CHECK_FALSE(find(ru, "true_peak"));
	CHECK(ru.verdict == Verdict::Improved);

	auto small_rise = improved_pair();
	small_rise.master_before.true_peak_db = -1.0;
	small_rise.master_after.true_peak_db = -0.5;
	const auto rs = small_rise.verify({cut(Band::UpperMid)});
	const auto* c = find(rs, "true_peak");
	REQUIRE(c);
	CHECK_FALSE(c->blocks);
	CHECK(rs.verdict == Verdict::Improved);

	auto fell = improved_pair();
	fell.master_before.true_peak_db = -0.5;
	fell.master_after.true_peak_db = -0.8;   // above the ceiling, but the move lowered it
	CHECK_FALSE(find(fell.verify({cut(Band::UpperMid)}), "true_peak"));
}

TEST_CASE("phase_drop: master or track correlation down more than 0.3 turns improved into regressed") {
	SECTION("master") {
		auto p = improved_pair();
		p.master_after.phase_correlation = 0.4;
		const auto r = p.verify({cut(Band::UpperMid)});
		const auto* c = find(r, "phase_drop");
		REQUIRE(c);
		CHECK(c->blocks);
		CHECK_FALSE(c->track);
		CHECK(r.verdict == Verdict::Regressed);
	}
	SECTION("track") {
		auto p = improved_pair();
		p.after[1].m.phase_correlation = 0.5;
		const auto r = p.verify({cut(Band::UpperMid)});
		const auto* c = find(r, "phase_drop");
		REQUIRE(c);
		CHECK(c->track == test::track_id(kOther));
		CHECK(r.verdict == Verdict::Regressed);
	}
	SECTION("a drop of 0.3 or less") {
		auto p = improved_pair();
		p.master_after.phase_correlation = 0.6;
		p.after[1].m.phase_correlation = 0.65;
		const auto r = p.verify({cut(Band::UpperMid)});
		CHECK_FALSE(find(r, "phase_drop"));
		CHECK(r.verdict == Verdict::Improved);
	}
}

TEST_CASE("track_lost: a baseline track missing from the verify window turns improved into regressed") {
	auto p = improved_pair();
	p.after.pop_back();
	const auto r = p.verify({cut(Band::UpperMid)});

	const auto* c = find(r, "track_lost");
	REQUIRE(c);
	CHECK(c->blocks);
	CHECK(c->track == test::track_id(kOther));
	CHECK(r.verdict == Verdict::Regressed);
	CHECK_FALSE(find(r, "mix_check_changed"));   // the leaf sum lost a track, which is not a moved fader
}

TEST_CASE("new_masking: a high alert with no high alert for that band and pair in the baseline regresses the trial") {
	auto p = improved_pair();
	p.after[0].cells = test::band_cells(Band::UpperMid, -20.0);
	p.after[1].cells = test::band_cells(Band::UpperMid, -20.0);
	const auto r = p.verify({cut(Band::UpperMid)});

	const auto* c = find(r, "new_masking");
	REQUIRE(c);
	CHECK(c->blocks);
	CHECK(c->message == "New high masking alert: Guitar masks Bass in upper_mid_2k_4k.");
	CHECK(r.expectations[0].met);
	CHECK(r.verdict == Verdict::Regressed);
}

TEST_CASE("new_masking: a pair already high in the baseline gives nothing, and one that rises from medium counts") {
	const auto masked = [](Pair& p, double other_before_db) {
		p.before[0].cells = test::band_cells(Band::UpperMid, -20.0);
		p.before[1].cells = test::band_cells(Band::UpperMid, other_before_db);
		p.after[0].cells = test::band_cells(Band::UpperMid, -20.0);
		p.after[1].cells = test::band_cells(Band::UpperMid, -20.0);
	};
	auto already = improved_pair();
	masked(already, -21.0);   // 1 dB apart: -0.5 dB, high
	const auto ra = already.verify({cut(Band::UpperMid)});
	CHECK_FALSE(find(ra, "new_masking"));
	CHECK(ra.verdict == Verdict::Improved);

	auto rose = improved_pair();
	masked(rose, -26.0);      // 6 dB apart: -3.96 dB, medium
	const auto rr = rose.verify({cut(Band::UpperMid)});
	CHECK(find(rr, "new_masking"));
	CHECK(rr.verdict == Verdict::Regressed);
}

TEST_CASE("an overlap_db expectation reads the pair's alert, and a high alert that drops out of the verify window is met") {
	Pair p;
	p.before[0].cells = test::band_cells(Band::UpperMid, -20.0);
	p.before[1].cells = test::band_cells(Band::UpperMid, -20.0);
	const auto r = p.verify({OverlapExpect{test::track_id(kOther), test::track_id(kMoved), Band::UpperMid}});

	CHECK(r.expectations[0].before == 0.0);
	CHECK(r.expectations[0].after == -10.0);
	CHECK(r.expectations[0].met);
	CHECK(r.verdict == Verdict::Improved);
}

TEST_CASE("an overlap_db expectation is not met when louder alerts push its pair out of a full verify list") {
	Pair p;
	for (auto* tracks : {&p.before, &p.after}) {
		(*tracks)[0].cells = test::band_cells(Band::UpperMid, -20.0);
		(*tracks)[1].cells = test::band_cells(Band::UpperMid, -28.0);   // 8 dB apart: -5.64 dB, unchanged
		for (const char* id : {"trk_0000c1", "trk_0000c2", "trk_0000c3", "trk_0000c4", "trk_0000c5"})
			tracks->emplace_back(id);
	}
	for (std::size_t i = 2; i < p.after.size(); ++i)
		p.after[i].cells = test::band_cells(Band::Sub, -20.0);   // 5 equal tracks: 10 pairs at -3.98 dB
	const auto r = p.verify({OverlapExpect{test::track_id(kOther), test::track_id(kMoved), Band::UpperMid}});

	CHECK_FALSE(r.expectations[0].met);
	CHECK(r.verdict == Verdict::Neutral);
}

TEST_CASE("mix_check_changed: a mix_check shift over 1.5 dB that no moved track explains invalidates the trial") {
	// Both tracks read 0 dB in every band, so the baseline master at 0 dB reads 3 dB under the leaf sum.
	auto fader = improved_pair();
	fader.master_after.bands_db.fill(-2.0);   // the master moved 2 dB and no track's bands did
	const auto r = fader.verify({cut(Band::UpperMid)});

	const auto* c = find(r, "mix_check_changed");
	REQUIRE(c);
	CHECK(c->blocks);
	CHECK(c->message.starts_with("The master moved 2.0 dB against the tracks"));
	CHECK(r.verdict == Verdict::Invalid);
}

TEST_CASE("mix_check_changed: the moved tracks' own band changes explain the shift they cause") {
	// A group move: both tracks down 2 dB under the master, so mix_check shifts by 2 dB.
	const auto group_move = [](Pair& p) {
		for (auto& t : p.after) t.m.bands_db.fill(-2.0);
	};
	auto moved = improved_pair();
	moved.after[1].layer.level = DbDelta{-2.0};
	group_move(moved);
	const auto rm = moved.verify({cut(Band::UpperMid)});
	CHECK_FALSE(find(rm, "mix_check_changed"));
	CHECK(rm.verdict == Verdict::Improved);

	auto unmoved = improved_pair();   // the same shift with no agent layer change behind it
	unmoved.after[0].layer = {};
	group_move(unmoved);
	CHECK(find(unmoved.verify({cut(Band::UpperMid)}), "mix_check_changed"));
}

TEST_CASE("mix_check_changed: silent while either window's mix_check is unknown") {
	auto p = improved_pair();
	for (auto* side : {&p.before, &p.after})
		for (auto& t : *side) t.role = Role::Group;   // no leaf track, so mix_check is unknown
	p.master_after.bands_db.fill(-2.0);
	const auto r = p.verify({cut(Band::UpperMid)});
	CHECK_FALSE(find(r, "mix_check_changed"));
	CHECK(r.verdict == Verdict::Improved);
}

TEST_CASE("invalid: a hand edit between the baseline and verify windows means the trial measured something else") {
	auto p = improved_pair();
	p.after[1].user_rev = 1;
	const auto r = p.verify({cut(Band::UpperMid)});

	const auto* c = find(r, "user_edit");
	REQUIRE(c);
	CHECK(c->blocks);
	CHECK(c->track == test::track_id(kOther));
	CHECK(r.verdict == Verdict::Invalid);
	CHECK(disposition(r.verdict) == Disposition::Rollback);
}

TEST_CASE("invalid outranks regressed when both apply") {
	auto p = improved_pair();
	p.after[1].user_rev = 1;
	p.after[1].m.lufs = -17.0;   // the expectation below moved the wrong way
	p.master_after.true_peak_db = -0.4;
	CHECK(p.verify({cut(Band::UpperMid), lufs_up(kOther)}).verdict == Verdict::Invalid);
}

TEST_CASE("a trial with no expectations is never improved") {
	auto p = improved_pair();
	CHECK(p.verify({}).verdict == Verdict::Neutral);
}

TEST_CASE("changes holds every track metric that moved 0.5 dB or more, and nothing smaller") {
	auto p = improved_pair();
	p.after[0].m.lufs = -18.4;              // 0.4 dB: left out
	p.after[1].m.bands_db[0] = -0.5;        // 0.5 dB: kept, with its band
	const auto r = p.verify({cut(Band::UpperMid)});

	REQUIRE(r.changes.size() == 2);
	CHECK(r.changes[0].track == test::track_id(kMoved));
	CHECK(r.changes[0].metric == "tonal_db");
	CHECK(r.changes[0].band == Band::UpperMid);
	CHECK(r.changes[0].before == 0.0);
	CHECK(r.changes[0].after == -3.0);
	CHECK(r.changes[1].track == test::track_id(kOther));
	CHECK(r.changes[1].metric == "bands_db");
	CHECK(r.changes[1].band == Band::Sub);
}
