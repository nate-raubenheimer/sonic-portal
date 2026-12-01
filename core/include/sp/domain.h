// Track domain model: what a track plugin owns and what the agent may change.
// Two layers per control. The USER layer is host-visible and automatable. The AGENT layer is
// additive, lives in plugin state only, and is the only thing the MCP server can touch.
#pragma once
#include <array>
#include <optional>
#include <string>
#include "sp/ids.h"
#include "sp/units.h"

namespace sp {

// The strip's EQ bands. In kEqBandKinds, band 1 is a low shelf, bands 2 to 4 are bells
// and band 5 is a high shelf.
inline constexpr int kEqBands = 5;

enum class EqBandKind : std::uint8_t { LowShelf, Bell, HighShelf };
inline constexpr std::array<EqBandKind, kEqBands> kEqBandKinds{
    EqBandKind::LowShelf, EqBandKind::Bell, EqBandKind::Bell, EqBandKind::Bell, EqBandKind::HighShelf};

// 1..5. Constructed only through make(), so an out-of-range band index cannot exist.
class BandIndex {
public:
    static constexpr std::optional<BandIndex> make(int one_based) noexcept {
        if (one_based < 1 || one_based > kEqBands) return std::nullopt;
        return BandIndex{static_cast<std::uint8_t>(one_based - 1)};
    }
    constexpr int one_based() const noexcept { return zero_ + 1; }   // 1..5, as the agent names the band
    constexpr std::size_t slot() const noexcept { return zero_; }    // 0..4, the index into the eq arrays
    friend constexpr bool operator==(BandIndex, BandIndex) = default;
private:
    constexpr explicit BandIndex(std::uint8_t z) noexcept : zero_(z) {}
    std::uint8_t zero_ = 0;
};

// What a track plugin sits on. Track is a leaf channel. Group is a bus that carries other tracks' audio.
// Master is the master bus. Unknown means neither the host nor the user said.
enum class Role : std::uint8_t { Track, Group, Master, Unknown };

// Where the name and role came from. The user always wins over the host.
enum class InfoSource : std::uint8_t { None, Host, User };

// A track's identity as the hub and the agent see it.
struct TrackInfo {
    TrackUid uid;
    std::string name;            // effective name
    InfoSource name_source = InfoSource::None;   // who set `name`
    Role role = Role::Unknown;   // pre-filled from CLAP IS_FOR_MASTER / VST3 MASTER namespace, user picks
    InfoSource role_source = InfoSource::None;   // who set `role`
    std::string group;           // free text, e.g. "Drums"
    std::optional<std::uint32_t> colour_argb;    // 0xAARRGGBB, when the host reports a track colour
};

// One EQ band as the user set it. Centre frequency in Hz, gain in dB, Q as a plain ratio.
struct EqBand {
    EqFreq freq = EqFreq::neutral();
    EqGain gain = EqGain::neutral();
    EqQ q = EqQ::neutral();
};

// Everything the human and the DAW own. Host parameters map 1:1 to these fields.
struct UserParams {
    LevelDb level = LevelDb::neutral();   // dB
    Pan pan = Pan::neutral();             // -1 is hard left, +1 hard right
    SideDb width = SideDb::neutral();     // M/S side gain in dB. Matches stereo_width_db in telemetry.
    std::array<EqBand, kEqBands> eq{};
    bool bypass = false;                  // the host's bypass parameter. admit() refuses moves on a bypassed track.
};

// The agent's offset on one EQ band. gain adds dB. freq is in octaves and q in log2 of a ratio, so
// effective() multiplies the user's value by 2^offset.
struct EqOffset {
    DbDelta gain{};
    OctDelta freq{};
    Log2Delta q{};
    friend constexpr bool operator==(const EqOffset&, const EqOffset&) = default;
};

// Additive offsets the agent has earned. Cumulative clamps apply to THIS struct, so the
// budget is "how far the agent has moved things from what the human set".
struct AgentLayer {
    DbDelta level{};    // dB
    PanDelta pan{};     // pan units
    DbDelta width{};    // dB of side gain
    std::array<EqOffset, kEqBands> eq{};
    DbDelta makeup{};   // auto gain after EQ moves. Own clamp (+-3 dB). Not counted against level budget.
    friend constexpr bool operator==(const AgentLayer&, const AgentLayer&) = default;
};

// A trial is a whole replacement layer plus the id of the trial that owns it. AgentState holds one
// optional<TrialLayer>, so "a trial layer with no id" and "an id with no layer" cannot be written down.
struct TrialLayer {
    TrialId id{};
    AgentLayer layer{};
};

// What the track plugin keeps for the agent.
struct AgentState {
    AgentLayer committed{};                 // persisted in the plugin state chunk
    std::optional<TrialLayer> trial{};      // volatile, never saved. A commit moves it into committed.
                                            // The dead-man timer, a rollback and a restore drop it.
    bool enabled = true;                    // user A/B switch for the whole agent layer

    // The trial layer while one is open, else the committed layer.
    constexpr const AgentLayer& active() const noexcept { return trial ? trial->layer : committed; }
};

// The four ways the hub may change a track's agent layer (wire message layer_set).
// Trial: set the trial layer. Commit: the trial becomes committed. Rollback: drop the trial.
// Restore: replace the committed layer with a checkpoint (revert_all).
enum class LayerOp : std::uint8_t { Trial, Commit, Rollback, Restore };

// The values the DSP uses for one block. Pure function of (user, active agent layer, A/B switch).
// Every control saturates at its absolute range, so the sound is always legal even when a user edit
// pushes user + offset past a bound. The makeup offset adds to level. EQ frequency and Q offsets are
// octaves and log2, so they multiply. Declared here, defined in sp-core.
UserParams effective(const UserParams& user, const AgentLayer& layer, bool agent_enabled) noexcept;

} // namespace sp
