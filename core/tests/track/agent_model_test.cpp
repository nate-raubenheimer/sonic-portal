// The track's agent layer: what each layer_set does to it, what it acks, and the dead-man timer.
// Added with P31, issue #41.
#include <catch2/catch_test_macros.hpp>
#include "sp/track_model.h"

using namespace sp;

namespace {

AgentLayer level(double db) {
    AgentLayer l;
    l.level = DbDelta{db};
    return l;
}

wire::LayerSet set(std::uint64_t trial, LayerOp op, std::uint32_t rev, AgentLayer layer = {}) {
    return wire::LayerSet{TrialId{trial}, op, layer, 50, rev};
}

void check_ok(const wire::LayerAck& ack, std::uint64_t trial, LayerOp op, std::uint32_t rev) {
    CHECK(ack.ok);
    CHECK(!ack.error);
    CHECK(ack.trial == TrialId{trial});
    CHECK(ack.op == op);
    CHECK(ack.layer_rev == rev);
}

void check_refused(const wire::LayerAck& ack, const char* why, std::uint32_t rev) {
    CHECK(!ack.ok);
    CHECK(ack.error == std::string(why));
    CHECK(ack.layer_rev == rev);
}

const UserParams user{};
constexpr Millis kDeadMan = Limits{}.disconnect_dead_man;

} // namespace

TEST_CASE("a trial plays over the committed layer and a commit keeps it", "[agent_model]") {
    AgentModel m;
    check_ok(m.apply(set(1, LayerOp::Trial, 1, level(3.0)), user), 1, LayerOp::Trial, 1);
    REQUIRE(m.state().trial);
    CHECK(m.state().trial->id == TrialId{1});
    CHECK(m.state().active() == level(3.0));
    CHECK(m.state().committed == AgentLayer{});
    CHECK(m.layer_rev() == 1);

    check_ok(m.apply(set(1, LayerOp::Commit, 2), user), 1, LayerOp::Commit, 2);
    CHECK(!m.state().trial);
    CHECK(m.state().committed == level(3.0));
    CHECK(m.layer_rev() == 2);
}

TEST_CASE("a rollback drops the trial and keeps the committed layer, with or without a trial", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(2.0)), user);
    m.apply(set(1, LayerOp::Commit, 2), user);
    m.apply(set(2, LayerOp::Trial, 3, level(4.0)), user);
    REQUIRE(m.state().active() == level(4.0));

    check_ok(m.apply(set(2, LayerOp::Rollback, 4), user), 2, LayerOp::Rollback, 4);
    CHECK(!m.state().trial);
    CHECK(m.state().active() == level(2.0));

    check_ok(m.apply(set(3, LayerOp::Rollback, 5), user), 3, LayerOp::Rollback, 5);   // nothing open: same end state
    CHECK(m.state().active() == level(2.0));
}

TEST_CASE("a restore replaces the committed layer from any distance inside the cumulative limit, and drops the trial", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(1.0)), user);
    AgentLayer checkpoint = level(-6.0);   // two steps away from zero, at the cumulative limit
    checkpoint.eq[2].gain = DbDelta{5.5};
    check_ok(m.apply(set(9, LayerOp::Restore, 7, checkpoint), user), 9, LayerOp::Restore, 7);
    CHECK(!m.state().trial);
    CHECK(m.state().committed == checkpoint);
    CHECK(m.layer_rev() == 7);
}

TEST_CASE("a repeated (trial, op, layer_rev) is acked again and changes nothing", "[agent_model]") {
    AgentModel m;
    const auto first = m.apply(set(1, LayerOp::Trial, 1, level(3.0)), user);
    // The same key with a different layer: still the message already applied, so the layer is not read.
    const auto again = m.apply(set(1, LayerOp::Trial, 1, level(-3.0)), user);
    check_ok(again, 1, LayerOp::Trial, 1);
    CHECK(again.trial == first.trial);
    CHECK(m.state().active() == level(3.0));

    m.apply(set(1, LayerOp::Commit, 2), user);
    check_ok(m.apply(set(1, LayerOp::Commit, 2), user), 1, LayerOp::Commit, 2);   // the trial is gone, yet it is a repeat
    CHECK(m.state().committed == level(3.0));
    CHECK(m.layer_rev() == 2);

    m.apply(set(2, LayerOp::Restore, 3, level(-1.0)), user);
    check_ok(m.apply(set(2, LayerOp::Restore, 3, level(-1.0)), user), 2, LayerOp::Restore, 3);
    CHECK(m.state().committed == level(-1.0));
}

TEST_CASE("a trial out of reach is refused with layer_outside_limits and changes nothing", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(1.0)), user);
    check_refused(m.apply(set(2, LayerOp::Trial, 2, level(4.0)), user), kLayerOutsideLimits, 1);   // the step is 3 dB
    REQUIRE(m.state().trial);
    CHECK(m.state().trial->id == TrialId{1});
    CHECK(m.state().active() == level(1.0));
    CHECK(m.layer_rev() == 1);

    SECTION("reach is measured from the committed layer and the user's value") {
        UserParams loud;
        loud.level = LevelDb::clamp(11.0);   // 1 dB below the top of the range
        check_refused(m.apply(set(3, LayerOp::Trial, 3, level(2.0)), loud), kLayerOutsideLimits, 1);
        check_ok(m.apply(set(4, LayerOp::Trial, 4, level(1.0)), loud), 4, LayerOp::Trial, 4);
    }
    SECTION("a refusal is not remembered as applied, so the same message is checked again") {
        check_refused(m.apply(set(2, LayerOp::Trial, 2, level(4.0)), user), kLayerOutsideLimits, 1);
    }
}

TEST_CASE("a restore beyond the cumulative limit is refused and changes nothing", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(2.0)), user);
    m.apply(set(1, LayerOp::Commit, 2), user);
    check_refused(m.apply(set(5, LayerOp::Restore, 3, level(6.5)), user), kLayerOutsideLimits, 2);
    CHECK(m.state().committed == level(2.0));
    CHECK(m.layer_rev() == 2);
}

TEST_CASE("a commit of a trial the track does not hold is refused with no_trial", "[agent_model]") {
    AgentModel m;
    check_refused(m.apply(set(1, LayerOp::Commit, 1), user), kNoTrial, 0);
    m.apply(set(2, LayerOp::Trial, 2, level(1.0)), user);
    check_refused(m.apply(set(3, LayerOp::Commit, 3), user), kNoTrial, 2);
    REQUIRE(m.state().trial);
    CHECK(m.state().trial->id == TrialId{2});
    CHECK(m.state().committed == AgentLayer{});
}

TEST_CASE("the dead-man drops the trial after exactly 10 s down, and never the committed layer", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(2.0)), user);
    m.apply(set(1, LayerOp::Commit, 2), user);
    m.apply(set(2, LayerOp::Trial, 3, level(4.0)), user);
    CHECK(!m.link(true, Millis{0}));
    CHECK(!m.link(false, Millis{1000}));
    CHECK(!m.link(false, Millis{1000 + kDeadMan.v - 1}));
    REQUIRE(m.state().trial);
    CHECK(m.link(false, Millis{1000 + kDeadMan.v}));
    CHECK(!m.state().trial);
    CHECK(m.state().committed == level(2.0));
    CHECK(m.layer_rev() == 3);

    CHECK(!m.link(false, Millis{1000 + 5 * kDeadMan.v}));   // nothing left to drop
    CHECK(m.state().committed == level(2.0));

    SECTION("the trial sent again after the drop plays again") {
        check_ok(m.apply(set(2, LayerOp::Trial, 3, level(4.0)), user), 2, LayerOp::Trial, 3);
        CHECK(m.state().active() == level(4.0));
    }
}

TEST_CASE("the hub coming back stops the dead-man, and the next loss starts it from zero", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(1.0)), user);
    m.link(false, Millis{0});
    m.link(true, Millis{kDeadMan.v - 1});
    CHECK(!m.link(false, Millis{kDeadMan.v + 5}));
    CHECK(!m.link(false, Millis{2 * kDeadMan.v + 4}));
    REQUIRE(m.state().trial);
    CHECK(m.link(false, Millis{2 * kDeadMan.v + 5}));
}

TEST_CASE("a saved project restores the committed layer, layer_rev and the A/B switch, with no trial", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(1.0)), user);
    m.restore_saved(level(-5.0), 41, false);
    CHECK(!m.state().trial);
    CHECK(m.state().committed == level(-5.0));
    CHECK(!m.state().enabled);
    CHECK(m.layer_rev() == 41);
    check_refused(m.apply(set(1, LayerOp::Commit, 42), user), kNoTrial, 41);

    SECTION("a layer no track could have saved loads as zero") {
        m.restore_saved(level(9.0), 7, true);
        CHECK(m.state().committed == AgentLayer{});
        CHECK(m.layer_rev() == 7);
    }
}

TEST_CASE("the A/B switch changes only enabled", "[agent_model]") {
    AgentModel m;
    m.apply(set(1, LayerOp::Trial, 1, level(1.0)), user);
    m.set_enabled(false);
    CHECK(!m.state().enabled);
    CHECK(m.state().active() == level(1.0));
    CHECK(m.layer_rev() == 1);
    m.set_enabled(true);
    CHECK(m.state().enabled);
}
