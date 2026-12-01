// mix_check: the master against the power sum of the leaf tracks (architecture section 7, pre-fader measurement).
// Added with P21, issue #31.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>
#include "../analyzer/golden.h"
#include "../support/snapshots.h"
#include "sp/snapshot_builder.h"

using namespace sp;
using Catch::Approx;

namespace {

golden::Stereo scaled(golden::Stereo s, double db) {
    const auto g = static_cast<float>(std::pow(10.0, db / 20.0));
    for (auto* ch : {&s.left, &s.right})
        for (float& x : *ch) x *= g;
    return s;
}

golden::Stereo sum(const golden::Stereo& a, const golden::Stereo& b) {
    golden::Stereo s = a;
    for (std::size_t i = 0; i < s.left.size(); ++i) {
        s.left[i] += b.left[i];
        s.right[i] += b.right[i];
    }
    return s;
}

BandArray<double> bands(const golden::Stereo& s) { return golden::analyze(s).metrics().bands_db; }

BandArray<double> filled(double db) {
    BandArray<double> b;
    b.fill(db);
    return b;
}

} // namespace

TEST_CASE("tracks that sum to the master read ok, and 3 dB on one track that the master does not see reads suspect") {
    // Two independent noise tracks, the second 6 dB down. The master is their sum, analysed as the master plugin would.
    const auto a = golden::noise(48000.0, 8.0, 1);
    const auto b = scaled(golden::noise(48000.0, 8.0, 2), -6.0);
    const auto master = bands(sum(a, b));

    const std::vector<BandArray<double>> same{bands(a), bands(b)};
    const MixCheck ok = mix_check(master, same);
    INFO("worst " << ok.worst_abs_db << " dB");
    CHECK(ok.status == MixCheckStatus::Ok);
    CHECK(ok.worst_abs_db < 0.5);

    // The track reads 3 dB up, as when its DAW fader came down 3 dB after the plugin, so the master does not follow.
    const std::vector<BandArray<double>> louder{bands(scaled(a, 3.0)), bands(b)};
    const MixCheck moved = mix_check(master, louder);
    INFO("worst after the move " << moved.worst_abs_db << " dB");
    CHECK(moved.status == MixCheckStatus::Suspect);
    for (int band = 0; band < kBands; ++band) CHECK(moved.diff_db[band] == Approx(-2.55).margin(0.3));
}

TEST_CASE("mix_check is unknown with no leaf track, and judges only the bands within 30 dB of the loudest") {
    CHECK(mix_check(filled(-20.0), {}).status == MixCheckStatus::Unknown);

    // The sub band holds noise 50 dB down, and there master and tracks disagree by 10 dB.
    auto master = filled(-20.0), track = filled(-20.0);
    master[0] = -70.0;
    track[0] = -80.0;
    const std::vector<BandArray<double>> one{track};
    const MixCheck quiet = mix_check(master, one);
    CHECK(quiet.status == MixCheckStatus::Ok);
    CHECK(quiet.diff_db[0] == 0.0);

    master[0] = -45.0;   // now within 30 dB, so it is judged
    const MixCheck judged = mix_check(master, one);
    CHECK(judged.status == MixCheckStatus::Suspect);
    CHECK(judged.diff_db[0] == Approx(35.0));
    CHECK(judged.worst_abs_db == Approx(35.0));

    const std::vector<BandArray<double>> silent{filled(-120.0), filled(-120.0)};
    CHECK(mix_check(filled(-120.0), silent).status == MixCheckStatus::Ok);
}

TEST_CASE("a snapshot's mix_check leaves out groups, which carry their children") {
    std::vector<test::FixtureTrack> tracks{test::FixtureTrack{"trk_00000a"}, test::FixtureTrack{"trk_00000b"},
                                           test::FixtureTrack{"trk_00000c"}};
    tracks[0].m.bands_db = filled(-23.0);
    tracks[1].m.bands_db = filled(-23.0);
    tracks[1].role = Role::Unknown;
    tracks[2].m.bands_db = filled(-20.0);   // the group bus of both
    tracks[2].role = Role::Group;
    Metrics master;
    master.bands_db = filled(-20.0);
    SnapshotBuilder builder;
    const auto s = test::build_snapshot(builder, master, tracks);

    CHECK(s->mix_check().status == MixCheckStatus::Ok);
    CHECK(s->mix_check().worst_abs_db == Approx(0.0103).margin(0.001));   // 10 log10(2) is 3.0103, not 3
}
