// Implements masking_verified from sp/hub.h.
#include <algorithm>
#include <array>
#include "sp/hub.h"

namespace sp::hub {
namespace {

// Hosts whose PDC alignment gate passed: P33 (issue #43) runs it in REAPER, O2 in Bitwig, Live and Logic. Each
// name is the host name as the master plugin reports it. None has passed yet.
constexpr std::array<std::string_view, 0> kMaskingVerified{};

} // namespace

bool masking_verified(std::string_view host) noexcept {
    return std::find(kMaskingVerified.begin(), kMaskingVerified.end(), host) != kMaskingVerified.end();
}

} // namespace sp::hub
