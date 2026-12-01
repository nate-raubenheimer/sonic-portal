// TrackId::parse and TrackId::from_uid (sp/ids.h). Added with P07, issue #17.
#include <catch2/catch_test_macros.hpp>
#include "sp/ids.h"

using sp::TrackId;

TEST_CASE("TrackId::parse accepts only trk_ and 6 lowercase hex chars") {
    REQUIRE(TrackId::parse("trk_a3f9c1").has_value());
    CHECK(TrackId::parse("trk_a3f9c1")->str() == "trk_a3f9c1");
    CHECK_FALSE(TrackId::parse("trk_A3F9C1").has_value());
    CHECK_FALSE(TrackId::parse("trk_a3f9c").has_value());
    CHECK_FALSE(TrackId::parse("trk_a3f9c12").has_value());
    CHECK_FALSE(TrackId::parse("trk_a3f9cg").has_value());
    CHECK_FALSE(TrackId::parse("trc_a3f9c1").has_value());
    CHECK_FALSE(TrackId::parse("").has_value());
}

TEST_CASE("TrackId::from_uid takes the first 3 uid bytes as hex and always parses") {
    sp::TrackUid uid;
    uid.u.bytes = {0xa3, 0xf9, 0xc1, 0xff, 0x00, 0x01};
    auto id = TrackId::from_uid(uid);
    CHECK(id.str() == "trk_a3f9c1");
    CHECK(TrackId::parse(id.str()) == id);
}
