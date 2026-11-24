// NDJSON framing for the track protocol: one JSON object per '\n'-terminated line.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace sp::net {

inline constexpr std::size_t kMaxLineBytes = std::size_t{4} << 20;
// A send is refused, and the connection dropped, once this many bytes already wait unsent.
// One line larger than this still goes out, so a 64 s window_result (about 1.4 MB) is never refused.
inline constexpr std::size_t kMaxSendBacklogBytes = std::size_t{1} << 20;

class LineReader {
public:
	// Appends bytes and moves each complete line, without its '\n', to `out`.
	// Returns false once a line passes kMaxLineBytes. Lines before it are still in `out`.
	bool feed(std::string_view bytes, std::vector<std::string>& out);

private:
	std::string buf_;
	std::size_t scanned_ = 0;
};

} // namespace sp::net
