// FileDiscoveryStore and user_discovery_dir: the hub records on disk, parsed with nlohmann/json and
// checked against the same rules as schemas/discovery/hub_record.json.
#include "sp/net/discovery.h"
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include "socket.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <pwd.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace sp::net {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ports::HubRecord;

// A loopback connect settles at once. The timeout matters only when a hung listener's backlog is full,
// and then the record counts as live.
constexpr int kProbeTimeoutMs = 250;

// "<digits>-<lowercase alphanumerics>", as the schema's pattern. It names a file, so nothing else passes.
bool valid_instance(std::string_view s) {
	auto dash = s.find('-');
	if (dash == 0 || dash == std::string_view::npos || dash + 1 == s.size()) return false;
	auto digit = [](char c) { return c >= '0' && c <= '9'; };
	auto lower_alnum = [&](char c) { return digit(c) || (c >= 'a' && c <= 'z'); };
	return std::all_of(s.begin(), s.begin() + dash, digit) && std::all_of(s.begin() + dash + 1, s.end(), lower_alnum);
}

std::string mcp_url_for(int port) { return "http://127.0.0.1:" + std::to_string(port) + "/mcp"; }

// 8-4-4-4-12 hex, as the schema's "uuid" format. Written lowercase, read in either case.
std::string uuid_str(const Uid128& u) {
	constexpr char kHex[] = "0123456789abcdef";
	std::string s;
	for (std::size_t i = 0; i < u.bytes.size(); ++i) {
		if (i == 4 || i == 6 || i == 8 || i == 10) s += '-';
		s += kHex[u.bytes[i] >> 4];
		s += kHex[u.bytes[i] & 15];
	}
	return s;
}

int hex_value(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

std::optional<Uid128> parse_uuid(const json& v) {
	if (!v.is_string()) return std::nullopt;
	const auto& s = v.get_ref<const std::string&>();
	if (s.size() != 36) return std::nullopt;
	Uid128 u;
	std::size_t b = 0;
	for (std::size_t i = 0; i < s.size();) {
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (s[i++] != '-') return std::nullopt;
			continue;
		}
		int hi = hex_value(s[i]), lo = hex_value(s[i + 1]);
		if (hi < 0 || lo < 0) return std::nullopt;
		u.bytes[b++] = static_cast<std::uint8_t>(hi * 16 + lo);
		i += 2;
	}
	return u;
}

std::optional<std::int64_t> parse_int(const json& v) {
	if (v.is_number_unsigned()) {
		auto u = v.get<std::uint64_t>();
		if (u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return std::nullopt;
		return static_cast<std::int64_t>(u);
	}
	if (v.is_number_integer()) return v.get<std::int64_t>();
	return std::nullopt;
}

json to_json(const HubRecord& r) {
	json j{{"session", uuid_str(r.session.u)}, {"label", r.label},   {"instance", r.instance},
	       {"pid", r.pid},                     {"standby", r.standby()}, {"started_unix_ms", r.started_unix_ms},
	       {"version", r.version}};
	if (r.listening) {
		j["port"] = r.listening->port;
		j["mcp_url"] = r.listening->mcp_url;
	}
	if (r.forked_from) j["forked_from"] = uuid_str(r.forked_from->u);
	return j;
}

// The schema's rules, plus an mcp_url that must name the record's own loopback port.
std::optional<HubRecord> parse_record(const json& j) {
	if (!j.is_object()) return std::nullopt;
	static const json kAbsent;
	auto at = [&](const char* key) -> const json& {
		auto it = j.find(key);
		return it == j.end() ? kAbsent : *it;
	};
	HubRecord r;
	auto session = parse_uuid(at("session"));
	auto pid = parse_int(at("pid"));
	auto started = parse_int(at("started_unix_ms"));
	const json &label = at("label"), &instance = at("instance"), &version = at("version"), &standby = at("standby");
	if (!session || !pid || !started || !label.is_string() || !instance.is_string() || !version.is_string() ||
	    !standby.is_boolean())
		return std::nullopt;
	if (*pid < 1 || *pid > std::numeric_limits<std::uint32_t>::max() || *started < 0) return std::nullopt;
	r.session = SessionId{*session};
	r.label = label.get<std::string>();
	r.instance = instance.get<std::string>();
	r.pid = static_cast<std::uint32_t>(*pid);
	r.started_unix_ms = *started;
	r.version = version.get<std::string>();
	if (!valid_instance(r.instance)) return std::nullopt;

	const json &port = at("port"), &mcp_url = at("mcp_url");
	if (standby.get<bool>()) {
		if (!port.is_null() || !mcp_url.is_null()) return std::nullopt;
	} else {
		auto p = parse_int(port);
		if (!p || *p < kFirstPort || *p > kLastPort || mcp_url != mcp_url_for(static_cast<int>(*p))) return std::nullopt;
		r.listening = ports::Listening{static_cast<int>(*p), mcp_url.get<std::string>()};
	}
	if (const json& forked = at("forked_from"); !forked.is_null()) {
		auto f = parse_uuid(forked);
		if (!f) return std::nullopt;
		r.forked_from = SessionId{*f};
	}
	return r;
}

std::optional<HubRecord> read_record(const fs::path& file) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return std::nullopt;
	std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	json j = json::parse(text, nullptr, false);
	if (j.is_discarded()) return std::nullopt;
	auto r = parse_record(j);
	if (!r || file.stem().string() != r->instance) return std::nullopt;
	return r;
}

// A process this user may not signal or open still counts as alive (EPERM, ERROR_ACCESS_DENIED).
bool process_alive(std::uint32_t pid) {
#ifdef _WIN32
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (h == nullptr) return GetLastError() == ERROR_ACCESS_DENIED;
	DWORD code = 0;
	bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
	CloseHandle(h);
	return alive;
#else
	// A pid above INT_MAX would become negative and name a process group.
	if (pid > static_cast<std::uint32_t>(std::numeric_limits<pid_t>::max())) return false;
	return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

// True only when the connect fails. A probe that cannot start, or times out, proves nothing.
bool port_refuses(int port) {
	SocketHandle s = os::open_socket(SOCK_STREAM);
	if (s == kNoSocket) return false;
	bool refused = false;
	if (os::set_nonblocking(s)) {
		if (os::connect_loopback(s, port) != 0) {
			refused = true;
		} else {
			pollfd p{os::native(s), POLLOUT, 0};
			refused = os::poll_sockets(&p, 1, kProbeTimeoutMs) > 0 && os::socket_error(s) != 0;
		}
	}
	os::close_socket(s);
	return refused;
}

void make_private_dir(const fs::path& dir) {
	if (fs::create_directories(dir)) fs::permissions(dir, fs::perms::owner_all);
}

#ifdef __APPLE__
// The account's home from the password database. A full App Sandbox host sets $HOME to its container,
// and every plugin of one user must find the same directory. A precaution: spike 01 saw no $HOME
// redirect (architecture section 5).
fs::path account_home() {
	long size = sysconf(_SC_GETPW_R_SIZE_MAX);
	std::string buf(size > 0 ? static_cast<std::size_t>(size) : 16384, '\0');
	passwd pw{};
	passwd* found = nullptr;
	if (getpwuid_r(getuid(), &pw, buf.data(), buf.size(), &found) != 0 || found == nullptr || found->pw_dir == nullptr)
		throw std::runtime_error("no home directory for this user");
	return found->pw_dir;
}
#endif

} // namespace

fs::path user_discovery_dir() {
#if defined(__APPLE__)
	return account_home() / "Library" / "Caches" / "SonicPortal";
#elif defined(_WIN32)
	wchar_t* local = nullptr;
	std::size_t len = 0;
	if (_wdupenv_s(&local, &len, L"LOCALAPPDATA") != 0 || local == nullptr) throw std::runtime_error("LOCALAPPDATA is not set");
	fs::path dir = fs::path(local) / "SonicPortal";
	std::free(local);
	return dir;
#else
	const char* runtime = std::getenv("XDG_RUNTIME_DIR");
	if (runtime == nullptr || *runtime == '\0') throw std::runtime_error("XDG_RUNTIME_DIR is not set");
	return fs::path(runtime) / "sonic-portal";
#endif
}

FileDiscoveryStore::FileDiscoveryStore(fs::path dir) : dir_(std::move(dir)), hubs_(dir_ / "hubs") {}

void FileDiscoveryStore::publish(const HubRecord& r) {
	if (!valid_instance(r.instance)) throw std::invalid_argument("bad discovery instance: " + r.instance);
	if (r.listening && r.listening->mcp_url != mcp_url_for(r.listening->port))
		throw std::invalid_argument("mcp_url does not name port " + std::to_string(r.listening->port));
	make_private_dir(dir_);
	make_private_dir(hubs_);
	fs::path temp = hubs_ / (r.instance + ".json.tmp");
	{
		std::ofstream out(temp, std::ios::binary | std::ios::trunc);
		out << to_json(r).dump();
		out.close();
		if (!out) throw fs::filesystem_error("write discovery record", temp, std::make_error_code(std::errc::io_error));
	}
	fs::rename(temp, hubs_ / (r.instance + ".json"));
}

void FileDiscoveryStore::withdraw(const std::string& instance) {
	if (!valid_instance(instance)) return;
	std::error_code ignored;
	fs::remove(hubs_ / (instance + ".json"), ignored);
}

std::vector<HubRecord> FileDiscoveryStore::list_live() {
	std::error_code ec;
	fs::directory_iterator it(hubs_, ec);
	if (ec == std::errc::no_such_file_or_directory) return {};
	if (ec) throw fs::filesystem_error("read discovery directory", hubs_, ec);

	std::vector<HubRecord> live;
	for (const fs::directory_entry& entry : it) {
		const fs::path& file = entry.path();
		if (file.extension() != ".json") continue;
		auto r = read_record(file);
		if (!r) continue;
		if (!process_alive(r->pid)) {
			std::error_code ignored;
			fs::remove(file, ignored);
			continue;
		}
		if (r->listening && port_refuses(r->listening->port)) continue;
		live.push_back(std::move(*r));
	}
	std::sort(live.begin(), live.end(), [](const HubRecord& a, const HubRecord& b) { return a.instance < b.instance; });
	return live;
}

} // namespace sp::net
