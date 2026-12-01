// C2 masking from sp/snapshot_builder.h, as docs/spikes/05-telemetry-dsp.md ("Chosen formula: C2") defines
// it. The 30 dB significance gate and the -3, -6 and -10 dB grades come from the same section.
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include "sp/snapshot_builder.h"

namespace sp {
namespace {

constexpr double kSignificanceDb = 30.0;   // a band counts for a pair only within this of each track's loudest band
constexpr double kTiny = 1e-30;   // floor for a silent sum, so log10 and the division stay finite

using CellSums = std::array<double, kCells>;

double db10(double p) { return 10.0 * std::log10(std::max(p, kTiny)); }

BandArray<double> per_band(const CellSums& cells) {
    BandArray<double> out{};
    for (int b = 0, k = 0; b < kBands; ++b)
        for (int i = 0; i < kCellsInBand[b]; ++i) out[b] += cells[k++];
    return out;
}

std::optional<Severity> grade(double overlap_db) {
    if (overlap_db >= -3.0) return Severity::High;
    if (overlap_db >= -6.0) return Severity::Medium;
    if (overlap_db >= -10.0) return Severity::Low;
    return std::nullopt;
}

} // namespace

std::vector<PairOverlap> c2_overlaps(std::span<const MaskingTrack> tracks) {
    std::size_t frames = std::numeric_limits<std::size_t>::max();
    for (const auto& t : tracks) frames = std::min(frames, t.cells->frames());
    // With no track, frames stays at its max and frames * kCells would overflow.
    const std::size_t n = tracks.size(), values = n ? frames * kCells : 0;

    // Each track's band levels, from its own cell sums, and every track's power together.
    std::vector<BandArray<double>> level_db(n);
    std::vector<BandArray<bool>> significant(n);
    CellSums all{};
    for (std::size_t i = 0; i < n; ++i) {
        CellSums own{};
        const float* p = tracks[i].cells->data().data();
        for (std::size_t row = 0; row < values; row += kCells)
            for (int k = 0; k < kCells; ++k) own[k] += p[row + k];
        for (int k = 0; k < kCells; ++k) all[k] += own[k];
        const BandArray<double> power = per_band(own);
        for (int b = 0; b < kBands; ++b) level_db[i][b] = db10(power[b]);
        const double loudest = *std::max_element(level_db[i].begin(), level_db[i].end());
        for (int b = 0; b < kBands; ++b) significant[i][b] = level_db[i][b] >= loudest - kSignificanceDb;
    }
    const BandArray<double> all_band = per_band(all);

    std::vector<PairOverlap> out;
    out.reserve(n * (n - (n > 0)) / 2);   // n choose 2, written so n == 0 does not wrap
    for (std::size_t a = 0; a < n; ++a) {
        const float* pa = tracks[a].cells->data().data();
        for (std::size_t b = a + 1; b < n; ++b) {
            const float* pb = tracks[b].cells->data().data();
            CellSums shared{};
            for (std::size_t row = 0; row < values; row += kCells)
                for (int k = 0; k < kCells; ++k) shared[k] += std::min(pa[row + k], pb[row + k]);
            const BandArray<double> both = per_band(shared);
            PairOverlap pair{a, b, {}, {}};
            for (int band = 0; band < kBands; ++band) {
                pair.overlap_db[band] = significant[a][band] && significant[b][band]
                                            ? db10(2.0 * both[band] / std::max(all_band[band], kTiny))
                                            : -std::numeric_limits<double>::infinity();
                pair.a_minus_b_db[band] = level_db[a][band] - level_db[b][band];
            }
            out.push_back(pair);
        }
    }
    return out;
}

std::vector<MaskingAlert> masking_alerts(std::span<const MaskingTrack> tracks) {
    std::vector<MaskingAlert> out;
    for (const auto& pair : c2_overlaps(tracks)) {
        for (int band = 0; band < kBands; ++band) {
            const auto severity = grade(pair.overlap_db[band]);
            if (!severity) continue;
            const double diff = pair.a_minus_b_db[band];
            const auto& a = tracks[pair.a].id;
            const auto& b = tracks[pair.b].id;
            out.push_back({static_cast<Band>(band), diff >= 0.0 ? std::array{a, b} : std::array{b, a},
                           pair.overlap_db[band], std::abs(diff), *severity});
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const MaskingAlert& x, const MaskingAlert& y) {
        return x.overlap_db > y.overlap_db;
    });
    if (out.size() > kMaxMaskingAlerts) out.erase(out.begin() + kMaxMaskingAlerts, out.end());
    return out;
}

} // namespace sp
