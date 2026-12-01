// Implements UserRev from sp/track_model.h, the user_rev rule of architecture section 6.
#include "sp/track_model.h"

namespace sp {
namespace {

std::array<double, UserRev::kControls> controls(const UserParams& u) noexcept {
    std::array<double, UserRev::kControls> out{};
    std::size_t i = 0;
    out[i++] = u.level.value();
    out[i++] = u.pan.value();
    out[i++] = u.width.value();
    for (const EqBand& band : u.eq) {
        out[i++] = band.freq.value();
        out[i++] = band.gain.value();
        out[i++] = band.q.value();
    }
    out[i] = u.bypass ? 1.0 : 0.0;
    return out;
}

} // namespace

void UserRev::observe(const UserParams& user, bool playing, std::optional<std::int64_t> position) noexcept {
    const auto now = controls(user);
    if (!seen_) {
        seen_ = true;
        last_ = now;
        playing_ = playing;
        position_ = position;
        return;
    }
    const bool moved_back = position && position_ && *position < *position_;
    bool bump = false;
    // The pass that was running ends here. A control that changed in exactly one of its blocks was edited.
    if (playing_ && (!playing || moved_back)) {
        for (const std::uint8_t c : changes_) bump = bump || c == 1;
        changes_.fill(0);
    }
    for (std::size_t i = 0; i < kControls; ++i) {
        if (now[i] == last_[i]) continue;
        if (!playing) bump = true;   // no automation plays while stopped, so any change is an edit
        else if (changes_[i] < 2) ++changes_[i];
    }
    if (bump) ++rev_;
    last_ = now;
    playing_ = playing;
    position_ = position;
}

} // namespace sp
