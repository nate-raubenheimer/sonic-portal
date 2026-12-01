// The per-user install token (architecture section 5): 32 random bytes as 64 lowercase hex characters,
// in a file only the user can read. Required for MCP HTTP and for hello. Never in a discovery record.
#pragma once
#include <filesystem>
#include <string>
#include "sp/ports.h"

namespace sp::net {

// <discovery dir>/token on macOS and Windows. $XDG_CONFIG_HOME/sonic-portal/token on Linux, falling back
// to ~/.config, because $XDG_RUNTIME_DIR is cleared at logout. Throws std::runtime_error with no home.
std::filesystem::path user_token_path();

// The file-backed ports::TokenFile. It caches nothing, so any thread may call it, and several processes
// may share one file.
class FileToken final : public ports::TokenFile {
public:
	// `file` is usually user_token_path(). Nothing touches the disk until the first call.
	explicit FileToken(std::filesystem::path file);

	// Reads the file on every call, so a replaced or purged file is picked up. When it is missing, writes
	// a new token to a 0600 temp file opened with O_EXCL and hard-links it into place, so concurrent
	// creators end with one token and no reader sees a partial file. On Windows the file gets no
	// user-only ACL yet (#51). Throws std::system_error, usually std::filesystem::filesystem_error,
	// when the file cannot be created or read, or holds anything but a token.
	std::string read_or_create() override;

private:
	std::filesystem::path file_;
};

} // namespace sp::net
