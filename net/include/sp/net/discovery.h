// Discovery records (architecture section 5): one JSON file per master at <dir>/hubs/<instance>.json,
// shaped by schemas/discovery/hub_record.json. Never holds the token.
#pragma once
#include <filesystem>
#include <string>
#include <vector>
#include "sp/ports.h"

namespace sp::net {

// ~/Library/Caches/SonicPortal on macOS, with the home directory from getpwuid and not $HOME.
// %LOCALAPPDATA%\SonicPortal on Windows, $XDG_RUNTIME_DIR/sonic-portal on Linux.
// Throws std::runtime_error when the platform does not name one.
std::filesystem::path user_discovery_dir();

class FileDiscoveryStore final : public ports::DiscoveryStore {
public:
	explicit FileDiscoveryStore(std::filesystem::path dir);

	// Writes a temp file and renames it over the record, so a reader sees the old record or the new one.
	// Throws std::invalid_argument when the instance is not "<digits>-<lowercase alphanumerics>" or the
	// mcp_url is not http://127.0.0.1:<port>/mcp, and std::filesystem::filesystem_error on I/O failure.
	void publish(const ports::HubRecord& r) override;

	// Removes the record. Best effort and never throws: a file it leaves behind goes stale with its pid.
	void withdraw(const std::string& instance) override;

	// Reads every record, sorted by instance. A record whose pid is dead is dropped and its file removed.
	// A record whose port refuses a connection is dropped and kept, since its process is still alive.
	// Unparseable files are skipped. A missing directory is an empty list. Throws
	// std::filesystem::filesystem_error when the directory exists but cannot be read, and the caller
	// then scans ports 47900..47909.
	std::vector<ports::HubRecord> list_live() override;

private:
	std::filesystem::path dir_;
	std::filesystem::path hubs_;
};

} // namespace sp::net
