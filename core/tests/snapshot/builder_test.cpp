// SnapshotBuilder: when a window completes, which reports it takes, eviction from the ring of 8, and
// stamps by value. Added with P07, issue #17.
#include <catch2/catch_test_macros.hpp>
#include <vector>
#include "../support/snapshots.h"
#include "sp/snapshot_builder.h"

using namespace sp;
using sp::test::track_id;
using sp::test::track_uid;

namespace {

Metrics loudness(double lufs) {
    Metrics m;
    m.lufs = lufs;
    return m;
}

TrackWindowResult result(WindowId window, std::size_t track, double lufs) {
    return {window, track_uid(track), loudness(lufs), *CellMatrix::make(0, {}), false};
}

ArmedTrack armed(std::size_t index, const char* id, std::uint32_t user_rev = 0, AgentLayer layer = {}) {
    return {track_uid(index), TrackStamp{track_id(id), user_rev, layer}, "Track", Role::Track, ""};
}

WindowSpec window(std::uint64_t id) {
    WindowSpec spec;
    spec.id = WindowId{id};
    return spec;
}

} // namespace

TEST_CASE("A snapshot exists only once the master and every armed track have reported") {
    SnapshotBuilder b;
    b.arm(window(7), {armed(0, "trk_00000a"), armed(1, "trk_00000b")});

    CHECK(b.report(result(WindowId{7}, 0, -20.0)) == nullptr);
    CHECK(b.report_master(WindowId{7}, loudness(-12.0)) == nullptr);
    CHECK(b.report(result(WindowId{6}, 1, -30.0)) == nullptr);   // another window
    CHECK(b.report(result(WindowId{7}, 5, -30.0)) == nullptr);   // a track that was not armed
    CHECK(b.find(SnapshotId{1}) == nullptr);

    auto s = b.report(result(WindowId{7}, 1, -18.0));
    REQUIRE(s != nullptr);
    CHECK(s->window().id == WindowId{7});
    CHECK(s->master().lufs == -12.0);
    REQUIRE(s->tracks().size() == 2);
    CHECK(s->tracks()[0].id == track_id("trk_00000a"));
    CHECK(s->tracks()[0].m.lufs == -20.0);
    CHECK(s->tracks()[1].id == track_id("trk_00000b"));
    CHECK(s->tracks()[1].m.lufs == -18.0);
    CHECK(s->masking().empty());   // no track sent cells
    CHECK(b.find(s->id()) == s);
}

TEST_CASE("The master's report is required even when no track is armed") {
    SnapshotBuilder b;
    b.arm(window(1), {});
    auto s = b.report_master(WindowId{1}, loudness(-14.0));
    REQUIRE(s != nullptr);
    CHECK(s->tracks().empty());
}

TEST_CASE("A completed window takes no further reports") {
    SnapshotBuilder b;
    b.arm(window(1), {armed(0, "trk_00000a")});
    b.report(result(WindowId{1}, 0, -20.0));
    REQUIRE(b.report_master(WindowId{1}, loudness(-12.0)) != nullptr);
    CHECK(b.report_master(WindowId{1}, loudness(-12.0)) == nullptr);
    CHECK(b.find(SnapshotId{2}) == nullptr);
}

TEST_CASE("A repeated report replaces the earlier one") {
    SnapshotBuilder b;
    b.arm(window(1), {armed(0, "trk_00000a")});
    b.report(result(WindowId{1}, 0, -20.0));
    b.report(result(WindowId{1}, 0, -21.0));
    auto s = b.report_master(WindowId{1}, loudness(-12.0));
    REQUIRE(s != nullptr);
    CHECK(s->tracks().at(0).m.lufs == -21.0);
}

TEST_CASE("Arming a new window drops the reports of the open one") {
    SnapshotBuilder b;
    b.arm(window(1), {armed(0, "trk_00000a")});
    b.report_master(WindowId{1}, loudness(-12.0));
    b.arm(window(2), {armed(0, "trk_00000a")});
    CHECK(b.report(result(WindowId{1}, 0, -20.0)) == nullptr);
    CHECK(b.report(result(WindowId{2}, 0, -20.0)) == nullptr);   // window 2 still lacks the master
    CHECK(b.report_master(WindowId{2}, loudness(-13.0)) != nullptr);
}

TEST_CASE("A cancelled window never completes") {
    SnapshotBuilder b;
    b.arm(window(3), {armed(0, "trk_00000a")});
    b.report_master(WindowId{3}, loudness(-12.0));
    b.cancel(WindowId{2});   // a stale cancel leaves window 3 open
    b.cancel(WindowId{3});
    CHECK(b.report(result(WindowId{3}, 0, -20.0)) == nullptr);
    CHECK(b.find(SnapshotId{1}) == nullptr);
}

TEST_CASE("A dropped track is left out, and dropping the last missing one completes the window") {
    SnapshotBuilder b;
    b.arm(window(1), {armed(0, "trk_00000a"), armed(1, "trk_00000b")});
    b.report(result(WindowId{1}, 0, -20.0));
    b.report_master(WindowId{1}, loudness(-12.0));
    auto s = b.drop(track_uid(1));
    REQUIRE(s != nullptr);
    REQUIRE(s->tracks().size() == 1);
    CHECK(s->tracks()[0].id == track_id("trk_00000a"));
    REQUIRE(s->stamps().size() == 1);
    CHECK(s->stamps()[0].id == track_id("trk_00000a"));
}

TEST_CASE("The ninth snapshot evicts the first") {
    SnapshotBuilder b;
    std::vector<std::shared_ptr<const Snapshot>> built;
    for (int i = 0; i < 9; ++i) built.push_back(test::build_snapshot(b, loudness(-12.0), {test::FixtureTrack("trk_00000a")}));

    for (std::size_t i = 1; i < built.size(); ++i) CHECK(built[i]->id().v == built[i - 1]->id().v + 1);
    CHECK(b.find(built[0]->id()) == nullptr);
    for (std::size_t i = 1; i < built.size(); ++i) CHECK(b.find(built[i]->id()) == built[i]);
    CHECK(built[0]->tracks().size() == 1);   // an evicted snapshot stays valid for whoever holds it
    CHECK(b.find(SnapshotId{0}) == nullptr);
    CHECK(b.find(SnapshotId{10}) == nullptr);
}

TEST_CASE("Stamps round-trip by value") {
    AgentLayer layer;
    layer.level = DbDelta{-1.5};
    layer.pan = PanDelta{0.25};
    layer.eq[2] = EqOffset{DbDelta{2.0}, OctDelta{-0.5}, Log2Delta{0.3}};
    layer.makeup = DbDelta{-0.7};

    test::FixtureTrack first("trk_a3f9c1");
    first.user_rev = 4000000001u;
    first.layer = layer;
    test::FixtureTrack second("trk_7be204");
    second.user_rev = 17u;

    SnapshotBuilder b;
    auto s = test::build_snapshot(b, loudness(-12.0), {first, second});
    REQUIRE(s->stamps().size() == 2);
    CHECK(s->stamps()[0].id == track_id("trk_a3f9c1"));
    CHECK(s->stamps()[0].user_rev == 4000000001u);
    CHECK(s->stamps()[0].layer == layer);
    CHECK(s->stamps()[1].id == track_id("trk_7be204"));
    CHECK(s->stamps()[1].user_rev == 17u);
    CHECK(s->stamps()[1].layer == AgentLayer{});
    CHECK_FALSE(s->stamps()[1].layer == layer);
}
