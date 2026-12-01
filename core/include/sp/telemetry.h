// Telemetry types: what a window measures, per track and for the master, and the Snapshot the hub builds from
// it. Definitions follow docs/spikes/05-telemetry-dsp.md. Every measurement is taken at the plugin's insert
// point, BEFORE the DAW fader and pan.
#pragma once
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "sp/domain.h"
#include "sp/ids.h"
#include "sp/units.h"

namespace sp {

// The 7 bands of spike #5, low to high. kBandNames and analyzer_detail::kBandEdgesHz give their edges.
enum class Band : std::uint8_t { Sub, Bass, LowMid, Mid, UpperMid, Presence, Air };
inline constexpr int kBands = 7;
inline constexpr int kCells = 30;   // 5,6,3,6,3,3,4 log-spaced cells inside the 7 bands

// One value per Band, indexed by static_cast<int>(band).
template <class T> using BandArray = std::array<T, kBands>;

// Each band's external name, in Band order. Each name carries its edges in Hz.
inline constexpr std::array<const char*, kBands> kBandNames{
    "sub_20_60", "bass_60_250", "low_mid_250_500", "mid_500_2k", "upper_mid_2k_4k", "presence_4k_8k", "air_8k_20k"};

// Metrics for one track, or the master, over one settled window. dB values are finite. -120 stands for silence.
struct Metrics {
    double lufs = -120.0;              // BS.1770-4 integrated over the window. -120 when no block passes the gates.
    double true_peak_db = -120.0;      // dBTP, 4x
    double crest_factor_db = 0.0;      // true peak minus gated RMS. 0 when no block passes the gates.
    std::optional<double> phase_correlation; // nullopt when a channel is silent
    double stereo_width_db = 0.0;      // 10 log10(S^2 / M^2), clamped +-60
    double balance_db = 0.0;           // R minus L, clamped +-60
    BandArray<double> bands_db{};      // absolute, AES17 scale
    BandArray<double> tonal_db{};      // each band over the 7 bands' total power, so gain-invariant
};

// frames x kCells float32 mean-square power, row major. frames * kCells == data.size() always.
class CellMatrix {
public:
    // nullopt unless data.size() == frames * kCells.
    static std::optional<CellMatrix> make(std::size_t frames, std::vector<float> data) {
        if (data.size() != frames * static_cast<std::size_t>(kCells)) return std::nullopt;
        return CellMatrix{frames, std::move(data)};
    }
    std::size_t frames() const noexcept { return frames_; }
    const std::vector<float>& data() const noexcept { return data_; }
private:
    CellMatrix(std::size_t f, std::vector<float> d) : frames_(f), data_(std::move(d)) {}
    std::size_t frames_ = 0;
    std::vector<float> data_;
};

// What the hub tells every track about one window. All positions are timeline samples, never wall clock.
// Each track's audio thread starts the window at exactly `start`, at a sample offset inside the block that
// contains it (rt::EpochRequest), so every track's first frame is the same timeline sample.
struct WindowSpec {
    WindowId id{};
    SamplePos start{};                 // first sample of the window on the host timeline, a multiple of cell_hop
    std::int64_t length_samples = 0;   // a whole number of loops
    std::int32_t loops = 1;
    double sample_rate = 48000.0;      // Hz
    // The tempo plan_window planned at. step() compares it to tell whether a baseline still fits the
    // transport. Hub only: window_arm does not carry it.
    double tempo_bpm = 120.0;
    // The FFT sizes and cell hop at 44.1 and 48 kHz. plan_window keeps these defaults. A track's Analyzer
    // scales its own sizes with the rate and does not read these fields.
    std::int32_t fft_n = 16384;        // bands
    std::int32_t cell_n = 4096;        // masking cells
    std::int32_t cell_hop = 1024;      // the shared frame grid: start and every frame centre are multiples
};

// One track's result for one window, as the hub hands it to SnapshotBuilder.
struct TrackWindowResult {
    WindowId window{};
    TrackUid track{};
    Metrics metrics{};
    CellMatrix cells;                  // aligned to WindowSpec's grid
    bool silent = false;               // metrics.lufs reads -120. The track's analysis thread sets it.
};

// C2 overlap_db grades from spike #5: Low from -10 dB, Medium from -6 dB, High from -3 dB.
enum class Severity : std::uint8_t { Low, Medium, High };

// A snapshot keeps only the strongest alerts, so a full list says nothing about a pair it leaves out.
inline constexpr std::size_t kMaxMaskingAlerts = 10;

// Two leaf tracks that compete in one band over the window, by spike #5's C2 metric.
struct MaskingAlert {
    Band band{};
    std::array<TrackId, 2> tracks;     // louder first
    double overlap_db = 0.0;           // C2, <= 0. 0 means only these two tracks hold the band, equal in every cell.
    double level_diff_db = 0.0;        // louder minus quieter, in that band
    Severity severity{};
};

// Does the master bus agree with the sum of the leaf tracks? A moved DAW fader shows up here.
// Ok when worst_abs_db is 1.5 dB or less, Suspect above that, Unknown when the window has no leaf tracks.
enum class MixCheckStatus : std::uint8_t { Ok, Suspect, Unknown };
struct MixCheck {
    MixCheckStatus status = MixCheckStatus::Unknown;
    BandArray<double> diff_db{};       // master minus power-sum of leaf tracks. 0 for a band >30 dB under the loudest.
    double worst_abs_db = 0.0;         // the largest |diff_db|
};

// One track's row in a Snapshot: who it is and what it measured.
struct TrackReading {
    TrackId id;
    std::string name;
    Role role = Role::Track;
    std::string group;
    Metrics m;
};

// What a track's controls were when the window was armed. Hub-side only, never sent to the agent.
// sp_apply's based_on compares these with the registry, which is how a stale view is caught.
struct TrackStamp {
    TrackId id;
    std::uint32_t user_rev = 0;        // the track's user-edit counter
    AgentLayer layer{};                // the agent layer that was playing (the trial layer in a verify window)
};

// A Snapshot exists only for a COMPLETE window. There is no "unsettled snapshot" type.
// Partial progress is reported by loop state (MeasureProgress), never as a snapshot.
// Only the hub's SnapshotBuilder can produce one (it is the sole friend).
class Snapshot {
public:
    SnapshotId id() const noexcept { return id_; }
    const WindowSpec& window() const noexcept { return window_; }
    const Metrics& master() const noexcept { return master_; }
    const std::vector<TrackReading>& tracks() const noexcept { return tracks_; }
    // Largest overlap_db first, at most kMaxMaskingAlerts.
    const std::vector<MaskingAlert>& masking() const noexcept { return masking_; }
    const MixCheck& mix_check() const noexcept { return mix_check_; }
    const std::vector<TrackStamp>& stamps() const noexcept { return stamps_; }
private:
    friend class SnapshotBuilder;
    Snapshot() = default;
    SnapshotId id_{};
    WindowSpec window_{};
    Metrics master_{};
    std::vector<TrackReading> tracks_;
    std::vector<MaskingAlert> masking_;
    MixCheck mix_check_{};
    std::vector<TrackStamp> stamps_;
};

// How far an open window has got. MCP replies carry it as mcp::Progress.
struct MeasureProgress {
    WindowId window{};
    std::int64_t samples_done = 0;     // Hub::progress estimates it from the wall clock since the arm
    std::int64_t samples_needed = 0;   // length_samples plus Analyzer::settle_samples at the window's rate
    std::int32_t tracks_reported = 0;
    std::int32_t tracks_expected = 0;
};

} // namespace sp
