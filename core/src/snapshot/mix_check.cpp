// Implements mix_check() from sp/snapshot_builder.h: architecture section 7, pre-fader measurement, point 3.
#include <algorithm>
#include <cmath>
#include "sp/snapshot_builder.h"

namespace sp {
namespace {

constexpr double kSilenceDb = -120.0;     // the telemetry's value for silence
constexpr double kJudgedWithinDb = 30.0;   // a band quieter than this below the loudest holds only noise
constexpr double kOkWithinDb = 1.5;       // the ok threshold in architecture section 7

double power(double db) { return db <= kSilenceDb ? 0.0 : std::pow(10.0, db / 10.0); }
double to_db(double p) { return p > 0.0 ? std::max(10.0 * std::log10(p), kSilenceDb) : kSilenceDb; }

} // namespace

MixCheck mix_check(const BandArray<double>& master_db, std::span<const BandArray<double>> leaves_db) {
    if (leaves_db.empty()) return {};
    BandArray<double> sum_db{}, louder{};
    for (int b = 0; b < kBands; ++b) {
        double p = 0.0;
        for (const auto& leaf : leaves_db) p += power(leaf[b]);
        sum_db[b] = to_db(p);
        louder[b] = std::max(master_db[b], sum_db[b]);
    }
    const double loudest = *std::max_element(louder.begin(), louder.end());
    MixCheck out;
    for (int b = 0; b < kBands; ++b) {
        if (louder[b] < loudest - kJudgedWithinDb) continue;
        out.diff_db[b] = master_db[b] - sum_db[b];
        out.worst_abs_db = std::max(out.worst_abs_db, std::abs(out.diff_db[b]));
    }
    out.status = out.worst_abs_db <= kOkWithinDb ? MixCheckStatus::Ok : MixCheckStatus::Suspect;
    return out;
}

} // namespace sp
