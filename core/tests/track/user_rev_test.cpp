// user_rev counts user edits, not automation playback (architecture section 6). Added with P31, issue #41.
#include <catch2/catch_test_macros.hpp>
#include "sp/track_model.h"

using namespace sp;

namespace {

constexpr std::uint32_t kStart = 1000;
constexpr std::int64_t kBlock = 512;

UserParams at_level(double db) {
    UserParams u;
    u.level = LevelDb::clamp(db);
    return u;
}

// A host playing 512-sample blocks from timeline sample 0. wrap() jumps back to 0, as a loop does.
struct Transport {
    UserRev rev{kStart};
    std::int64_t position = 0;

    void play(const UserParams& u) {
        rev.observe(u, true, position);
        position += kBlock;
    }
    void stop(const UserParams& u) { rev.observe(u, false, position); }
    void wrap() { position = 0; }
};

} // namespace

TEST_CASE("the first block only records the values", "[user_rev]") {
    UserRev rev{kStart};
    rev.observe(at_level(-3.0), false, std::nullopt);
    CHECK(rev.rev() == kStart);
}

TEST_CASE("a change while stopped bumps at once, once per block", "[user_rev]") {
    UserRev rev{kStart};
    rev.observe(at_level(0.0), false, 0);
    rev.observe(at_level(0.0), false, 0);
    CHECK(rev.rev() == kStart);
    UserParams both = at_level(-1.0);
    both.pan = Pan::clamp(0.5);
    rev.observe(both, false, 0);   // two controls in one block
    CHECK(rev.rev() == kStart + 1);
    UserParams bypassed = both;
    bypassed.bypass = true;
    rev.observe(bypassed, false, 0);
    CHECK(rev.rev() == kStart + 2);
    bypassed.eq[4].q = EqQ::clamp(2.0);
    rev.observe(bypassed, false, std::nullopt);
    CHECK(rev.rev() == kStart + 3);
}

TEST_CASE("a value that changes in two or more blocks of one loop pass is automation and never bumps", "[user_rev]") {
    Transport t;
    t.stop(at_level(0.0));
    for (int pass = 0; pass < 3; ++pass) {
        for (int b = 0; b < 8; ++b) t.play(at_level(b < 4 ? -2.0 : -1.0 + b * 0.1));
        t.wrap();
    }
    t.stop(at_level(-1.0 + 7 * 0.1));
    CHECK(t.rev.rev() == kStart);
}

TEST_CASE("a value that changes in exactly two blocks of a pass is automation", "[user_rev]") {
    Transport t;
    t.stop(at_level(0.0));
    t.play(at_level(0.0));
    t.play(at_level(-1.0));
    t.play(at_level(-1.0));
    t.play(at_level(-2.0));
    t.stop(at_level(-2.0));
    CHECK(t.rev.rev() == kStart);
}

TEST_CASE("a single change in a pass bumps when the pass ends, not before", "[user_rev]") {
    Transport t;
    t.stop(at_level(0.0));
    t.play(at_level(0.0));
    t.play(at_level(-4.0));
    for (int b = 0; b < 6; ++b) t.play(at_level(-4.0));
    CHECK(t.rev.rev() == kStart);

    SECTION("the pass ends at stop") {
        t.stop(at_level(-4.0));
        CHECK(t.rev.rev() == kStart + 1);
    }
    SECTION("the pass ends at a loop wrap") {
        t.wrap();
        t.play(at_level(-4.0));
        CHECK(t.rev.rev() == kStart + 1);
    }
}

TEST_CASE("a loop wrap starts a new pass, so one change in each of two passes bumps twice", "[user_rev]") {
    Transport t;
    t.stop(at_level(0.0));
    t.play(at_level(0.0));
    t.play(at_level(-1.0));
    t.play(at_level(-1.0));
    t.wrap();
    t.play(at_level(-1.0));
    CHECK(t.rev.rev() == kStart + 1);
    t.play(at_level(-2.0));
    t.play(at_level(-2.0));
    t.stop(at_level(-2.0));
    CHECK(t.rev.rev() == kStart + 2);
}

TEST_CASE("without a position the pass runs from start to stop", "[user_rev]") {
    UserRev rev{kStart};
    rev.observe(at_level(0.0), false, std::nullopt);
    rev.observe(at_level(-1.0), true, std::nullopt);
    rev.observe(at_level(-1.0), true, std::nullopt);
    rev.observe(at_level(-2.0), true, std::nullopt);
    rev.observe(at_level(-2.0), false, std::nullopt);
    CHECK(rev.rev() == kStart);
}

TEST_CASE("a single edit to each of two controls in one pass bumps once when it ends", "[user_rev]") {
    Transport t;
    t.stop(at_level(0.0));
    t.play(at_level(0.0));
    UserParams u = at_level(-1.0);
    t.play(u);
    u.width = SideDb::clamp(-3.0);
    t.play(u);
    t.stop(u);
    CHECK(t.rev.rev() == kStart + 1);
}
