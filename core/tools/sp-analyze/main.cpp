// sp-analyze [--cells] <file.wav>: prints the Analyzer's metrics for a stereo WAV file as JSON, so a real
// render can be checked against other meters and the oracle. --cells adds the masking cell matrix.
// sp-analyze --masking <a.wav> <b.wav> ...: the C2 overlap of every pair of files in every band (null where the
// band does not count for the pair) and the masking alerts a snapshot of those tracks would carry. Reads PCM
// 16, 24 and 32 bit, and float 32 and 64 bit.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "sp/analyzer.h"
#include "sp/snapshot_builder.h"

namespace {

struct Wav {
    double sample_rate = 0;
    std::vector<float> left, right;
};

// The little-endian unsigned integer in the `bytes` bytes at p.
std::uint32_t le(const unsigned char* p, int bytes) {
    std::uint32_t v = 0;
    for (int i = bytes - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

// One sample at p as a float, full scale 1.0.
float sample(const unsigned char* p, bool is_float, int bits) {
    if (is_float && bits == 32) {
        float f;
        std::uint32_t u = le(p, 4);
        std::memcpy(&f, &u, 4);
        return f;
    }
    if (is_float && bits == 64) {
        std::uint64_t u = le(p, 4) | (std::uint64_t{le(p + 4, 4)} << 32);
        double d;
        std::memcpy(&d, &u, 8);
        return static_cast<float>(d);
    }
    // Signed PCM: shift the sample to the top of 32 bits, then scale so full scale is 1.0.
    const auto v = static_cast<std::int32_t>(le(p, bits / 8) << (32 - bits));
    return static_cast<float>(v / 2147483648.0);
}

std::optional<Wav> read_wav(const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path;
        return std::nullopt;
    }
    const std::vector<unsigned char> b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0) {
        error = "not a RIFF WAVE file";
        return std::nullopt;
    }
    int format = 0, channels = 0, bits = 0;
    std::uint32_t rate = 0;
    const unsigned char* data = nullptr;
    std::size_t data_size = 0;
    for (std::size_t at = 12; at + 8 <= b.size();) {
        const std::size_t size = le(&b[at + 4], 4);
        // Pointer arithmetic, not &b[at + 8], which indexes past the end when the file ends on a chunk header.
        const unsigned char* body = b.data() + at + 8;
        // A chunk cut short by the end of the file reads what is there.
        const std::size_t avail = std::min(size, b.size() - at - 8);
        if (std::memcmp(&b[at], "fmt ", 4) == 0 && avail >= 16) {
            format = static_cast<int>(le(body, 2));
            channels = static_cast<int>(le(body + 2, 2));
            rate = le(body + 4, 4);
            bits = static_cast<int>(le(body + 14, 2));
            // WAVE_FORMAT_EXTENSIBLE: the real format code is the first 2 bytes of the SubFormat GUID.
            if (format == 0xFFFE && avail >= 26) format = static_cast<int>(le(body + 24, 2));
        } else if (std::memcmp(&b[at], "data", 4) == 0) {
            data = body;
            data_size = avail;
        }
        at += 8 + size + (size & 1);    // RIFF pads an odd-sized chunk to an even length
    }
    const bool is_float = format == 3;
    const bool supported = (format == 1 && (bits == 16 || bits == 24 || bits == 32)) ||
                           (is_float && (bits == 32 || bits == 64));
    if (!data || !supported) {
        error = "need PCM 16, 24 or 32 bit or float 32 or 64 bit audio, got format " + std::to_string(format) + " with " +
                std::to_string(bits) + " bits";
        return std::nullopt;
    }
    if (channels != 2) {
        error = "need 2 channels, got " + std::to_string(channels);
        return std::nullopt;
    }
    if (rate < 8000) {
        error = "need a sample rate of 8000 Hz or more, got " + std::to_string(rate);
        return std::nullopt;
    }
    const std::size_t width = static_cast<std::size_t>(bits / 8);
    const std::size_t frames = data_size / (2 * width);
    Wav w{static_cast<double>(rate), std::vector<float>(frames), std::vector<float>(frames)};
    for (std::size_t i = 0; i < frames; ++i) {
        w.left[i] = sample(data + 2 * i * width, is_float, bits);
        w.right[i] = sample(data + (2 * i + 1) * width, is_float, bits);
    }
    return w;
}

} // namespace

// --masking: each file is one leaf track of the same window, and frame t of every file is the same sample.
int masking(int count, char** paths) {
    using Json = nlohmann::ordered_json;
    std::vector<sp::CellMatrix> cells;
    double rate = 0;
    for (int i = 0; i < count; ++i) {
        std::string error;
        const std::optional<Wav> wav = read_wav(paths[i], error);
        if (wav && rate != 0 && wav->sample_rate != rate) error = "every file needs the first file's sample rate";
        if (!wav || !error.empty()) {
            std::fprintf(stderr, "sp-analyze: %s: %s\n", paths[i], error.c_str());
            return 1;
        }
        rate = wav->sample_rate;
        sp::Analyzer analyzer(wav->sample_rate);
        analyzer.push(wav->left.data(), wav->right.data(), wav->left.size());
        cells.push_back(analyzer.cells());
    }
    std::vector<sp::MaskingTrack> tracks;
    for (int i = 0; i < count; ++i) {
        char id[32];
        std::snprintf(id, sizeof id, "trk_%06x", i + 1);
        tracks.push_back({*sp::TrackId::parse(id), &cells[static_cast<std::size_t>(i)]});
    }
    const auto file_of = [&](const sp::TrackId& id) {
        const auto it = std::find_if(tracks.begin(), tracks.end(), [&](const sp::MaskingTrack& t) { return t.id == id; });
        return paths[it - tracks.begin()];
    };
    Json pairs = Json::array(), alerts = Json::array();
    for (const auto& p : sp::c2_overlaps(tracks)) {
        Json overlap;
        for (int b = 0; b < sp::kBands; ++b)
            overlap[sp::kBandNames[b]] = std::isfinite(p.overlap_db[b]) ? Json(p.overlap_db[b]) : Json();
        pairs.push_back({{"files", {paths[p.a], paths[p.b]}}, {"overlap_db", overlap}});
    }
    constexpr std::array<const char*, 3> kSeverity{"low", "medium", "high"};
    for (const auto& a : sp::masking_alerts(tracks))
        alerts.push_back({{"band", sp::kBandNames[static_cast<std::size_t>(a.band)]},
                          {"files", {file_of(a.tracks[0]), file_of(a.tracks[1])}},
                          {"overlap_db", a.overlap_db},
                          {"level_diff_db", a.level_diff_db},
                          {"severity", kSeverity[static_cast<std::size_t>(a.severity)]}});
    std::size_t frames = cells[0].frames();
    for (const auto& c : cells) frames = std::min(frames, c.frames());
    const Json out{{"frames", frames}, {"pairs", pairs}, {"alerts", alerts}};
    std::printf("%s\n", out.dump(1).c_str());
    return 0;
}

int main(int argc, char** argv) {
    if (argc >= 4 && std::strcmp(argv[1], "--masking") == 0) return masking(argc - 2, argv + 2);
    const bool with_cells = argc == 3 && std::strcmp(argv[1], "--cells") == 0;
    if (argc != 2 && !with_cells) {
        std::fprintf(stderr, "usage: sp-analyze [--cells] <file.wav>\n       sp-analyze --masking <a.wav> <b.wav> ...\n");
        return 2;
    }
    const char* path = argv[argc - 1];
    std::string error;
    const std::optional<Wav> wav = read_wav(path, error);
    if (!wav) {
        std::fprintf(stderr, "sp-analyze: %s: %s\n", path, error.c_str());
        return 1;
    }
    sp::Analyzer analyzer(wav->sample_rate);
    analyzer.push(wav->left.data(), wav->right.data(), wav->left.size());
    const sp::Metrics m = analyzer.metrics();
    using Json = nlohmann::ordered_json;     // keys in the order written
    Json bands, tonal;
    for (int b = 0; b < sp::kBands; ++b) {
        bands[sp::kBandNames[b]] = m.bands_db[b];
        tonal[sp::kBandNames[b]] = m.tonal_db[b];
    }
    Json out{
        {"file", path},
        {"sample_rate", wav->sample_rate},
        {"seconds", static_cast<double>(wav->left.size()) / wav->sample_rate},
        {"lufs", m.lufs},
        {"true_peak_db", m.true_peak_db},
        {"crest_factor_db", m.crest_factor_db},
        {"phase_correlation", m.phase_correlation ? Json(*m.phase_correlation) : Json()},
        {"stereo_width_db", m.stereo_width_db},
        {"balance_db", m.balance_db},
        {"bands_db", bands},
        {"tonal_db", tonal},
    };
    if (with_cells) {
        // One row of kCells per frame, on the same AES17 dB scale as bands_db.
        const sp::CellMatrix cells = analyzer.cells();
        Json rows = Json::array();
        for (std::size_t f = 0; f < cells.frames(); ++f) {
            Json row = Json::array();
            for (int k = 0; k < sp::kCells; ++k) {
                const double p = cells.data()[f * sp::kCells + k];
                row.push_back(std::max(10.0 * std::log10(std::max(2.0 * p, 1e-30)), -120.0));
            }
            rows.push_back(std::move(row));
        }
        out["cell_fft"] = analyzer.cell_fft_size();
        out["cell_hop"] = analyzer.cell_fft_size() / 4;
        out["cells_db"] = std::move(rows);
    }
    std::printf("%s\n", out.dump(1).c_str());
    return 0;
}
