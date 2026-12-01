// choose_hub and should_standby (sp/discovery_rules.h): one case per binding rule, the picker, the
// duplicate track and the standby tie-break. Added with P23, issue #33.
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "sp/discovery_rules.h"

using namespace sp;
using namespace sp::discovery;
using ports::HubRecord;

namespace {

SessionId session(std::uint8_t n) {
    SessionId s;
    s.u.bytes[0] = n;
    return s;
}

HubRecord hub(std::string instance, SessionId s, std::uint32_t pid, int port, std::int64_t started = 1000) {
    HubRecord r;
    r.session = s;
    r.label = "project " + instance;
    r.instance = std::move(instance);
    r.pid = pid;
    r.listening = ports::Listening{port, "http://127.0.0.1:" + std::to_string(port) + "/mcp"};
    r.started_unix_ms = started;
    r.version = "0.1.0";
    return r;
}

HubRecord standby(HubRecord r) {
    r.listening.reset();
    return r;
}

// The instance the choice binds to, or "wait", or "pick:" plus the offered instances.
std::string outcome(const HubChoice& c) {
    if (auto* b = std::get_if<Bind>(&c)) return b->hub.instance;
    if (std::holds_alternative<Wait>(c)) return "wait";
    std::string s = "pick:";
    for (const HubRecord& h : std::get<Pick>(c).hubs) s += " " + h.instance;
    return s;
}

const SessionId kA = session(1), kB = session(2), kC = session(3);

} // namespace

TEST_CASE("Rule 1: a bound track binds to its session's hub, even when another hub shares its process") {
    std::vector<HubRecord> live{hub("10-same", kA, 10, 47900), hub("20-mine", kB, 20, 47901)};
    CHECK(outcome(choose_hub(live, {.bound_session = kB, .pid = 10, .parent_pid = 1})) == "20-mine");
}

TEST_CASE("Rule 1: a bound track whose hub is absent waits and never switches") {
    std::vector<HubRecord> live{hub("10-only", kA, 10, 47900)};
    CHECK(outcome(choose_hub(live, {.bound_session = kB, .pid = 10, .parent_pid = 1})) == "wait");
}

TEST_CASE("Rule 1: a standby record of the bound session does not count") {
    std::vector<HubRecord> live{standby(hub("20-standby", kB, 20, 0))};
    CHECK(outcome(choose_hub(live, {.bound_session = kB})) == "wait");
}

TEST_CASE("Rule 1: of two listening hubs with the bound session, the one that started first wins") {
    std::vector<HubRecord> live{hub("31-later", kB, 31, 47901, 2000), hub("30-first", kB, 30, 47900, 1000)};
    CHECK(outcome(choose_hub(live, {.bound_session = kB})) == "30-first");
}

TEST_CASE("Rule 2: an unbound track binds to the one hub in its own process") {
    std::vector<HubRecord> live{hub("10-other", kA, 10, 47900), hub("20-mine", kB, 20, 47901)};
    CHECK(outcome(choose_hub(live, {.bound_session = std::nullopt, .pid = 20, .parent_pid = 1})) == "20-mine");
}

TEST_CASE("Rule 2: an out-of-process track binds to the hub in its parent process") {
    std::vector<HubRecord> live{hub("10-other", kA, 10, 47900), hub("20-daw", kB, 20, 47901)};
    CHECK(outcome(choose_hub(live, {.bound_session = std::nullopt, .pid = 21, .parent_pid = 20})) == "20-daw");
}

TEST_CASE("Rule 3: an unbound track binds to the only live hub, whatever its process") {
    std::vector<HubRecord> live{hub("10-only", kA, 10, 47900), standby(hub("11-standby", kA, 11, 0))};
    CHECK(outcome(choose_hub(live, {.bound_session = std::nullopt, .pid = 99, .parent_pid = 1})) == "10-only");
}

TEST_CASE("Rule 4: two hubs and no process match show the picker with both") {
    std::vector<HubRecord> live{hub("10-a", kA, 10, 47900), hub("20-b", kB, 20, 47901)};
    CHECK(outcome(choose_hub(live, {.bound_session = std::nullopt, .pid = 99, .parent_pid = 1})) == "pick: 10-a 20-b");
}

TEST_CASE("Rule 4: two projects in the track's own process show the picker, because rule 2 gives two answers") {
    std::vector<HubRecord> live{hub("10-a", kA, 10, 47900), hub("10-b", kB, 10, 47901)};
    CHECK(outcome(choose_hub(live, {.bound_session = std::nullopt, .pid = 10, .parent_pid = 1})) == "pick: 10-a 10-b");
}

TEST_CASE("An unbound track with no live hub waits") {
    std::vector<HubRecord> live{standby(hub("10-standby", kA, 10, 0))};
    CHECK(outcome(choose_hub(live, {.bound_session = std::nullopt, .pid = 10, .parent_pid = 1})) == "wait");
}

TEST_CASE("A duplicate track waits until a hub forked from its session appears, then binds to it") {
    HubRecord original = hub("10-original", kA, 10, 47900);
    TrackSide track{.bound_session = kA, .pid = 99, .parent_pid = 1, .duplicate = true};
    CHECK(outcome(choose_hub({original}, track)) == "wait");

    HubRecord fork = hub("11-fork", kC, 11, 47901);
    fork.forked_from = kA;
    HubRecord unrelated = hub("12-other", kB, 12, 47902);
    CHECK(outcome(choose_hub({original, fork, unrelated}, track)) == "11-fork");
}

TEST_CASE("should_standby: a later master yields to a live, listening holder of its session") {
    HubRecord first = hub("10-first", kA, 10, 47900, 1000);
    HubRecord later = standby(hub("20-later", kA, 20, 0, 2000));
    CHECK(should_standby(later, {first, later}));
    CHECK_FALSE(should_standby(first, {first, later}));
}

TEST_CASE("should_standby: a tie on started_unix_ms goes to the smaller instance string") {
    HubRecord low = hub("10-aaa", kA, 10, 47900, 1000);
    HubRecord high = hub("10-bbb", kA, 10, 47901, 1000);
    CHECK(should_standby(high, {low, high}));
    CHECK_FALSE(should_standby(low, {low, high}));
}

TEST_CASE("should_standby: another session, a standby holder, or no holder never forces standby") {
    HubRecord self = standby(hub("20-self", kA, 20, 0, 2000));
    CHECK_FALSE(should_standby(self, {hub("10-other", kB, 10, 47900, 1000), self}));
    CHECK_FALSE(should_standby(self, {standby(hub("10-standby", kA, 10, 0, 1000)), self}));
    CHECK_FALSE(should_standby(self, {self}));
    CHECK_FALSE(should_standby(self, {}));
}
