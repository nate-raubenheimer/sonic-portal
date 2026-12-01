// LineReader: splits a byte stream into lines and enforces kMaxLineBytes.
#include "sp/net/line_socket.h"

namespace sp::net {

bool LineReader::feed(std::string_view bytes, std::vector<std::string>& out) {
	buf_.append(bytes);
	std::size_t start = 0;
	for (;;) {
		std::size_t nl = buf_.find('\n', scanned_);
		if (nl == std::string::npos) break;
		if (nl - start > kMaxLineBytes) return false;
		out.emplace_back(buf_, start, nl - start);
		start = nl + 1;
		scanned_ = start;
	}
	// The rest has no newline, so the next feed searches only the new bytes. A partial line of several
	// MB is not rescanned on every read.
	buf_.erase(0, start);
	scanned_ = buf_.size();
	return buf_.size() <= kMaxLineBytes;
}

} // namespace sp::net
