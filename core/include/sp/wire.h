// Track <-> hub wire protocol. Newline-delimited JSON over one TCP connection that the track opens.
// Direction is part of the type: a hub cannot send a Hello and a track cannot send a LayerSet.
// JSON field names and shapes are in schemas/wire/*.json. These structs mirror them. Architecture
// section 4 describes the protocol. sp/wire_codec.h converts these structs to and from lines.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "sp/domain.h"
#include "sp/ids.h"
#include "sp/loop.h"
#include "sp/telemetry.h"

namespace sp::wire {

inline constexpr int kProtocolMajor = 1;       // breaking change bumps this. New optional fields do not.
inline constexpr std::size_t kMaxLineBytes = 4u << 20;   // 4 MiB, sized for a 64 s cell matrix as base64
inline constexpr int kHubPortFirst = 47900, kHubPortCount = 10;   // 47900..47909 on 127.0.0.1 only

// The plugin format the track runs as. Wire names "vst3", "au", "clap".
enum class HostFamily : std::uint8_t { Vst3, Au, Clap };

// The protocol majors a track speaks, both ends inclusive. The schema requires each to be at least 1.
struct ProtoRange { int min = 1, max = 1; };

// What a track remembers about its binding. Lets the hub recognise a plugin after reload or reconnect.
struct Resume {
    std::optional<SessionId> bound_session;      // saved in the track's state
    std::uint32_t layer_rev = 0;                 // revision of the committed layer the track holds
    std::optional<TrialId> trial;                // trial layer the track still holds, if any. JSON null when none.
};

// ---- track -> hub ----------------------------------------------------------------------------
// The first line a track sends on a connection. The hub answers with Welcome or Reject.
struct Hello {
    ProtoRange proto;
    std::string token;                           // 64 lowercase hex chars from the token file (architecture section 5). Wrong token: Reject BadToken.
    TrackUid uid;                                // a UUID string on the wire
    // The track's process id and its parent's. Binding uses them to tell hubs in different DAW
    // processes apart, as a tie break only (architecture section 4).
    std::uint32_t pid = 0;
    std::uint32_t parent_pid = 0;
    HostFamily format = HostFamily::Vst3;
    std::string plugin_version;
    Resume resume;
};
struct TrackState {                               // sent after welcome, and on every change
    TrackInfo info;                               // info.uid is not sent. The hub knows the uid from hello, so a parsed info.uid is zero.
    UserParams user;                              // user.bypass travels as the top-level "bypass". A line without it reads as false.
    AgentState agent;                             // committed layer + optional trial (the trial is volatile)
    std::uint32_t layer_rev = 0;                  // bumped by every layer change: layer_set, Bake, Clear
    std::uint32_t user_rev = 0;                   // bumped by a user edit, not by automation playback. Random start per instance.
    double sample_rate = 48000.0;                 // Hz
    std::int32_t latency_samples = 0;             // the plugin's latency. The schema requires >= 0.
    bool suspended = false;                       // host stopped calling processBlock
};
// The track's answer to one LayerSet. trial and op echo that LayerSet.
struct LayerAck {
    TrialId trial{};
    LayerOp op{};
    bool ok = true;
    std::optional<std::string> error;             // why ok is false, e.g. "layer_outside_limits" or "no_trial"
    std::uint32_t layer_rev = 0;                  // the track's layer_rev after the LayerSet. A refused one leaves it unchanged.
};
struct WindowResult {                             // the hub knows the track from the connection, so it is not sent
    WindowId window{};
    Metrics metrics{};
    CellMatrix cells;                            // on the wire: "frames" and "cells_f32le_b64" (float32 LE, base64)
    bool silent = false;                          // no block passed the loudness gates, so metrics.lufs is the -120 floor
};
// Sent in place of a WindowResult when the track cannot measure an armed window.
enum class AbortReason : std::uint8_t { TransportStopped, TransportJumped, HostSuspended, Overrun, SampleRateChanged, Missed };
struct WindowAbort { WindowId window{}; AbortReason reason{}; };

// ---- hub -> track ----------------------------------------------------------------------------
// The hub's identity. The track's hub picker shows it when bind_to_hub is false.
struct HubInfo {
    SessionId session;
    std::string label;                            // the project label
    std::uint32_t pid = 0;
    std::string version;
};
struct Welcome {
    int proto = 1;                                // the highest major both sides speak
    HubInfo hub;
    TrackId track_id;                             // hub's short id for this track
    bool bind_to_hub = true;                      // false: more than one hub fits. Track UI must ask the human.
    std::int64_t heartbeat_ms = 1000;             // heartbeat period in ms. The schema requires >= 100.
};
// Why the hub refused a hello. ProtoUnsupported: the proto ranges do not overlap. SessionMismatch:
// the track is bound to another session. DuplicateTrack: a live connection already has this uid.
// Malformed: the first line is not a valid hello. TrackIdTaken: a live track with another uid has the
// same TrackId::from_uid, so the agent could not tell the two apart.
enum class RejectCode : std::uint8_t { ProtoUnsupported, BadToken, SessionMismatch, DuplicateTrack, HubShuttingDown, Malformed,
                                       TrackIdTaken };
struct Reject { RejectCode code{}; std::string message; };   // message says why, in prose
struct LayerSet {                                 // the only message that changes what the agent layer does
    TrialId trial{};
    LayerOp op{};                                 // see LayerOp in domain.h
    AgentLayer layer{};                           // ignored for Commit and Rollback. Re-checked with check_layer().
    std::int64_t ramp_ms = 50;                    // how long the track ramps to the new layer. 0..2000 on the wire.
    std::uint32_t layer_rev = 0;                  // rev the track must report after applying
};
struct WindowArm { WindowSpec spec; };            // the net thread copies it into rt::EpochRequest
struct WindowCancel { WindowId window{}; };
struct AgentEnable { bool enabled = true; };      // A/B bypass of the agent layer from the master UI
struct Bye { std::string why; };

// ---- both ways -------------------------------------------------------------------------------
// "ping" or "pong" on the wire. A pong echoes the n of the ping it answers.
struct Heartbeat { bool is_pong = false; std::uint64_t n = 0; };

using ToHub   = std::variant<Hello, TrackState, LayerAck, WindowResult, WindowAbort, Heartbeat>;
using ToTrack = std::variant<Welcome, Reject, LayerSet, WindowArm, WindowCancel, AgentEnable, Bye, Heartbeat>;

// One line on the wire: {"v":1,"id":n,"re":m?,"t":"...", ...}. `id` is the sender's counter, `re` answers a request id.
// `v` is always kProtocolMajor, so it is not stored. A heartbeat never carries `re`.
// A line with an unknown `t` is ignored and logged, never answered. A version mismatch surfaces only
// through Hello.proto, which the hub answers with Reject ProtoUnsupported.
template <class Msg>
struct Envelope { Seq id{}; std::optional<Seq> re; Msg body; };

} // namespace sp::wire
