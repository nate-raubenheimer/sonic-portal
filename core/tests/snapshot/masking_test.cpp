// C2 masking against docs/spikes/05-telemetry-dsp.md. The plain cases build cells by hand. The [.golden] case runs
// the spike's masking cases (1 to 12 and 8b, then case 1 at -20 dB) through the Analyzer, on the oracle's own
// signals (export_masking.py). Added with P21, issue #31.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>
#include "../analyzer/golden.h"
#include "../support/snapshots.h"
#include "sp/snapshot_builder.h"

using namespace sp;
using Catch::Approx;

namespace {

struct Tracks {
    std::vector<CellMatrix> cells;
    std::vector<MaskingTrack> list;

    explicit Tracks(std::vector<CellMatrix> c) : cells(std::move(c)) {
        for (std::size_t i = 0; i < cells.size(); ++i) list.push_back({id(i), &cells[i]});
    }
    static TrackId id(std::size_t i) {
        char s[32];
        std::snprintf(s, sizeof s, "trk_%06zx", i + 1);
        return test::track_id(s);
    }
};

double two_track_overlap(double gap_db) { return 10.0 * std::log10(2.0 / (std::pow(10.0, gap_db / 10.0) + 1.0)); }

// A CellMatrix of `frames` rows. Each row lists its non-zero cells as (cell, power) pairs.
CellMatrix rows(std::size_t frames, const std::vector<std::vector<std::pair<int, float>>>& per_frame) {
    std::vector<float> data(frames * kCells, 0.0f);
    for (std::size_t f = 0; f < frames; ++f)
        for (const auto& [cell, p] : per_frame[f]) data[f * kCells + static_cast<std::size_t>(cell)] = p;
    return *CellMatrix::make(frames, std::move(data));
}

constexpr int kFirstMidCell = 5 + 6 + 3;   // mid_500_2k's first cell

} // namespace

TEST_CASE("two tracks alone in a band, X dB apart, overlap by 10 log10(2 / (10^(X/10) + 1)), louder track first") {
    struct Row { double gap_db; std::optional<Severity> severity; };
    for (const Row row : {Row{0.0, Severity::High}, Row{4.7, Severity::High}, Row{6.0, Severity::Medium},
                          Row{8.3, Severity::Medium}, Row{12.0, Severity::Low}, Row{12.7, Severity::Low},
                          Row{13.0, std::nullopt}}) {
        INFO("gap " << row.gap_db << " dB");
        // The quieter track comes first in the input.
        const Tracks t({test::band_cells(Band::UpperMid, -20.0 - row.gap_db), test::band_cells(Band::UpperMid, -20.0)});
        const auto pairs = c2_overlaps(t.list);
        REQUIRE(pairs.size() == 1);
        CHECK(pairs[0].overlap_db[static_cast<int>(Band::UpperMid)] == Approx(two_track_overlap(row.gap_db)).margin(1e-6));
        const auto alerts = masking_alerts(t.list);
        if (!row.severity) {
            CHECK(alerts.empty());
            continue;
        }
        REQUIRE(alerts.size() == 1);
        CHECK(alerts[0].band == Band::UpperMid);
        CHECK(alerts[0].severity == *row.severity);
        CHECK(alerts[0].level_diff_db == Approx(row.gap_db).margin(1e-6));
        CHECK(alerts[0].tracks[0] == (row.gap_db > 0.0 ? Tracks::id(1) : Tracks::id(0)));
    }
}

TEST_CASE("n equal tracks in a band overlap pairwise by 10 log10(2/n)") {
    for (std::size_t n : {3u, 5u, 8u}) {
        std::vector<CellMatrix> cells(n, test::band_cells(Band::Mid, -18.0));
        const Tracks t(std::move(cells));
        for (const auto& p : c2_overlaps(t.list))
            CHECK(p.overlap_db[static_cast<int>(Band::Mid)] == Approx(10.0 * std::log10(2.0 / static_cast<double>(n))).margin(1e-6));
    }
}

TEST_CASE("a band counts for a pair only within 30 dB of each track's loudest band") {
    const auto loud_bass_and = [](double upper_mid_db) {
        auto cells = test::band_cells(Band::Bass, -20.0);
        const auto upper = test::band_cells(Band::UpperMid, upper_mid_db);
        std::vector<float> data = cells.data();
        for (std::size_t i = 0; i < data.size(); ++i) data[i] += upper.data()[i];
        return *CellMatrix::make(cells.frames(), std::move(data));
    };
    const Tracks in({loud_bass_and(-49.0), test::band_cells(Band::UpperMid, -49.0)});
    const auto kept = masking_alerts(in.list);
    REQUIRE(kept.size() == 1);
    CHECK(kept[0].band == Band::UpperMid);

    const Tracks out({loud_bass_and(-51.0), test::band_cells(Band::UpperMid, -51.0)});
    CHECK(masking_alerts(out.list).empty());
    CHECK(c2_overlaps(out.list)[0].overlap_db[static_cast<int>(Band::UpperMid)] == -INFINITY);
}

TEST_CASE("the minimum is taken per cell and per frame, so tracks that take turns or share no cell do not collide") {
    const float p = 1e-3f;
    const Tracks turns({rows(4, {{{kFirstMidCell, p}}, {}, {{kFirstMidCell, p}}, {}}),
                        rows(4, {{}, {{kFirstMidCell, p}}, {}, {{kFirstMidCell, p}}})});
    CHECK(masking_alerts(turns.list).empty());

    const std::vector<std::pair<int, float>> low{{kFirstMidCell, p}}, high{{kFirstMidCell + 5, p}};
    const Tracks apart({rows(2, {low, low}), rows(2, {high, high})});
    CHECK(masking_alerts(apart.list).empty());

    const Tracks together({rows(2, {low, low}), rows(2, {low, low})});
    REQUIRE(masking_alerts(together.list).size() == 1);
    CHECK(masking_alerts(together.list)[0].overlap_db == Approx(0.0).margin(1e-9));
}

TEST_CASE("alerts are sorted strongest first and capped at 10, keeping the strongest") {
    std::vector<CellMatrix> cells;
    for (int i = 0; i < 7; ++i) cells.push_back(test::band_cells(Band::Mid, -20.0 - 0.7 * i));
    const Tracks t(std::move(cells));
    std::vector<double> every;
    for (const auto& p : c2_overlaps(t.list)) every.push_back(p.overlap_db[static_cast<int>(Band::Mid)]);
    REQUIRE(every.size() == 21);
    std::sort(every.rbegin(), every.rend());
    REQUIRE(every[20] >= -10.0);   // all 21 pairs would alert

    const auto alerts = masking_alerts(t.list);
    REQUIRE(alerts.size() == 10);
    for (std::size_t i = 0; i < alerts.size(); ++i) CHECK(alerts[i].overlap_db == Approx(every[i]).margin(1e-9));
}

TEST_CASE("a snapshot's alerts count leaf tracks only, and a track that sent no cells sits out") {
    std::vector<test::FixtureTrack> tracks{test::FixtureTrack{"trk_00000a"}, test::FixtureTrack{"trk_00000b"},
                                           test::FixtureTrack{"trk_00000c"}, test::FixtureTrack{"trk_00000d"}};
    tracks[0].role = Role::Track;
    tracks[1].role = Role::Unknown;
    tracks[2].role = Role::Group;     // carries both of the others
    for (int i = 0; i < 3; ++i) tracks[i].cells = test::band_cells(Band::Presence, -24.0);
    SnapshotBuilder builder;
    const auto s = test::build_snapshot(builder, Metrics{}, tracks);

    REQUIRE(s->masking().size() == 1);
    const auto& a = s->masking()[0];
    CHECK(a.tracks[0] == test::track_id("trk_00000a"));
    CHECK(a.tracks[1] == test::track_id("trk_00000b"));
    CHECK(a.band == Band::Presence);
    CHECK(a.overlap_db == Approx(0.0).margin(1e-9));   // the group's power is not in the denominator
    CHECK(a.severity == Severity::High);
}

TEST_CASE("the spike #5 masking cases get the C2 column's severity on the oracle's signals", "[.golden]") {
    const std::filesystem::path dir = std::filesystem::path(SP_GOLDEN_DIR) / "masking";
    if (!std::filesystem::exists(dir / "masking.json")) SKIP("no " << (dir / "masking.json").string());
    const golden::json doc = golden::json::parse(std::ifstream(dir / "masking.json"));

    // In the order run_all.section_masking measures them. The last is case 1 with every track 20 dB down.
    struct Case { const char* name; std::optional<Severity> c2; };
    const std::vector<Case> spike{
        {"1 two tracks, 2-4 kHz, equal level", Severity::High},
        {"2 same, B 12 dB lower", Severity::Low},
        {"3 same band, disjoint 1/3 octaves", std::nullopt},
        {"4 different bands", std::nullopt},
        {"5 identical 1 kHz sine on both", Severity::High},
        {"6 five equal tracks in 500 Hz-2 kHz", Severity::Medium},
        {"7 loud 1 kHz sine, broadband noise 30 dB lower", std::nullopt},
        {"8 kick and bass alternating every 500 ms", std::nullopt},
        {"8b kick and bass alternating every 250 ms", std::nullopt},
        {"9 kick and bass together", Severity::High},
        {"10 case 1 after a -6 dB cut on B", Severity::Medium},
        {"11 neighbours more than a critical band apart", std::nullopt},
        {"12 neighbours inside one critical band", Severity::Low},
        {"1 after -20 dB on every track", Severity::High},
    };
    const auto& cases = doc["cases"];
    REQUIRE(cases.size() == spike.size());
    std::vector<double> got;
    for (std::size_t c = 0; c < spike.size(); ++c) {
        INFO(spike[c].name);
        std::vector<CellMatrix> cells;
        for (const auto& ref : cases[c]["tracks"])
            cells.push_back(golden::analyze(golden::load(dir, ref, cases[c]["fs"])).cells());
        const Tracks t(std::move(cells));

        double strongest = -INFINITY;
        std::string band = "None";
        for (const auto& p : c2_overlaps(t.list))
            for (int b = 0; b < kBands; ++b)
                if (p.overlap_db[b] > strongest) {
                    strongest = p.overlap_db[b];
                    band = kBandNames[b];
                }
        const auto alerts = masking_alerts(t.list);
        const std::optional<Severity> severity = alerts.empty() ? std::nullopt : std::optional(alerts[0].severity);
        const auto& oracle = cases[c]["oracle_db"];
        CHECK(severity == spike[c].c2);
        CHECK(band == (cases[c]["band"].is_null() ? "None" : cases[c]["band"].get<std::string>()));
        if (oracle.is_null()) {
            CHECK(strongest == -INFINITY);
        } else {
            CHECK(std::fabs(strongest - oracle.get<double>()) <= 0.05);
        }
        static constexpr const char* kSeverity[] = {"low", "medium", "high"};
        const double from_oracle = oracle.is_null() ? -INFINITY : oracle.get<double>();
        std::printf("%-48s %-6s %9.3f dB  oracle %9.3f dB  |diff| %.1e  %s\n", spike[c].name,
                    severity ? kSeverity[static_cast<int>(*severity)] : "none", strongest, from_oracle,
                    oracle.is_null() ? 0.0 : std::fabs(strongest - from_oracle), band.c_str());
        got.push_back(strongest);
    }
    CHECK(got[13] == Approx(-0.34).margin(0.05));
    CHECK(got[10] == Approx(-3.96).margin(0.05));
}
