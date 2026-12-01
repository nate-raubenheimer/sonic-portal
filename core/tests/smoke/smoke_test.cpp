// Proves the test runner builds, links sp-core and its JSON library, and runs. Added with P01,
// issue #10.
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <nlohmann/json.hpp>
#include "sp/units.h"

TEST_CASE("Quantity saturates to its range and maps NaN to neutral") {
	CHECK(sp::LevelDb::clamp(100.0).value() == sp::LevelDb::hi);
	CHECK(sp::LevelDb::clamp(std::numeric_limits<double>::quiet_NaN()) == sp::LevelDb::neutral());
	CHECK_FALSE(sp::Pan::make(1.5).has_value());
}

TEST_CASE("nlohmann/json parses a wire line") {
	auto line = nlohmann::json::parse(R"({"t":"heartbeat"})");
	CHECK(line.at("t") == "heartbeat");
}
