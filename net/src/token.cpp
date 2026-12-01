// FileToken and user_token_path: the install token on disk, created once per user and read on every use.
#include "sp/net/token.h"
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include "sp/net/discovery.h"

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if !defined(__APPLE__)
#include <sys/random.h>
#endif
#endif

namespace sp::net {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kTokenBytes = 32;

#ifndef _WIN32
std::error_code last_error() { return {errno, std::generic_category()}; }
#endif

std::string random_hex(std::size_t bytes) {
	std::vector<std::uint8_t> b(bytes);
#if defined(__APPLE__)
	arc4random_buf(b.data(), b.size());
#elif defined(_WIN32)
	std::random_device rd;   // MSVC documents it as cryptographically secure
	for (auto& v : b) v = static_cast<std::uint8_t>(rd());
#else
	for (std::size_t got = 0; got < b.size();) {
		ssize_t n = ::getrandom(b.data() + got, b.size() - got, 0);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) throw std::system_error(last_error(), "getrandom");
		got += static_cast<std::size_t>(n);
	}
#endif
	constexpr char kHex[] = "0123456789abcdef";
	std::string s;
	for (std::uint8_t v : b) {
		s += kHex[v >> 4];
		s += kHex[v & 15];
	}
	return s;
}

bool valid_token(std::string_view s) {
	if (s.size() != kTokenBytes * 2) return false;
	for (char c : s)
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
	return true;
}

// The token, or nullopt when there is no file. A file that exists but yields no token throws.
std::optional<std::string> read_token(const fs::path& file) {
	std::error_code ec;
	if (!fs::exists(file, ec)) {
		if (ec) throw fs::filesystem_error("check token file", file, ec);
		return std::nullopt;
	}
	std::ifstream in(file, std::ios::binary);
	if (!in) throw fs::filesystem_error("open token file", file, std::make_error_code(std::errc::permission_denied));
	// A token is 64 characters plus a newline. Reading at most 256 bytes keeps a huge file from being
	// loaded, and still fails it as no token.
	std::string text(256, '\0');
	in.read(text.data(), static_cast<std::streamsize>(text.size()));
	text.resize(static_cast<std::size_t>(in.gcount()));
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
	if (!valid_token(text)) throw fs::filesystem_error("token file holds no token", file, std::make_error_code(std::errc::invalid_argument));
	return text;
}

// A new file only the user can read, holding `content` on disk before it returns.
void write_private(const fs::path& file, const std::string& content) {
#ifdef _WIN32
	// TODO(#51): give the file a user-only ACL. Until then it takes the directory's default ACL.
	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	out << content;
	out.close();
	if (!out) throw fs::filesystem_error("write token file", file, std::make_error_code(std::errc::io_error));
#else
	int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
	if (fd < 0) throw fs::filesystem_error("create token file", file, last_error());
	bool ok = ::fchmod(fd, S_IRUSR | S_IWUSR) == 0;   // the umask may have cleared a bit of 0600
	for (std::size_t at = 0; ok && at < content.size();) {
		ssize_t n = ::write(fd, content.data() + at, content.size() - at);
		if (n < 0 && errno == EINTR) continue;
		ok = n > 0;
		if (ok) at += static_cast<std::size_t>(n);
	}
	ok = ok && ::fsync(fd) == 0;
	std::error_code why = ok ? std::error_code{} : last_error();
	::close(fd);
	if (!ok) {
		std::error_code ignored;
		fs::remove(file, ignored);
		throw fs::filesystem_error("write token file", file, why);
	}
#endif
}

void make_private_dir(const fs::path& dir) {
	if (fs::create_directories(dir)) fs::permissions(dir, fs::perms::owner_all);
}

// A hard link fails when the name exists, so of several racing creators exactly one installs its token,
// and the name only ever points at a complete file.
void install_new_token(const fs::path& file) {
	make_private_dir(file.parent_path());
	fs::path temp = file;
	temp += "." + random_hex(8) + ".tmp";
	write_private(temp, random_hex(kTokenBytes) + "\n");
	std::error_code ec;
	fs::create_hard_link(temp, file, ec);
	std::error_code ignored;
	fs::remove(temp, ignored);
	if (ec && ec != std::errc::file_exists) throw fs::filesystem_error("install token file", temp, file, ec);
}

} // namespace

fs::path user_token_path() {
#if defined(__APPLE__) || defined(_WIN32)
	return user_discovery_dir() / "token";
#else
	const char* config = std::getenv("XDG_CONFIG_HOME");
	if (config != nullptr && *config != '\0') return fs::path(config) / "sonic-portal" / "token";
	const char* home = std::getenv("HOME");
	if (home == nullptr || *home == '\0') throw std::runtime_error("HOME is not set");
	return fs::path(home) / ".config" / "sonic-portal" / "token";
#endif
}

FileToken::FileToken(fs::path file) : file_(std::move(file)) {}

std::string FileToken::read_or_create() {
	if (auto token = read_token(file_)) return *token;
	install_new_token(file_);
	if (auto token = read_token(file_)) return *token;
	throw fs::filesystem_error("token file vanished after it was created", file_, std::make_error_code(std::errc::no_such_file_or_directory));
}

} // namespace sp::net
