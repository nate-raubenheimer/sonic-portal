// FileToken and user_token_path against temp directories: creation, re-reads, corrupt files, racing
// creators in forked processes, and the file mode. Part of test-net (net.unit).
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <string>
#include <system_error>
#include <vector>
#include "sp/net/token.h"

#ifndef _WIN32
#include <cstdlib>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace sp::net;
namespace fs = std::filesystem;

namespace {

// A fresh directory under the system temp directory, never the user's real token.
struct TempDir {
	fs::path path;
	TempDir() {
		std::random_device rd;
		path = fs::temp_directory_path() / ("sp-token-test-" + std::to_string(rd()) + std::to_string(rd()));
		fs::create_directories(path);
	}
	TempDir(const TempDir&) = delete;
	TempDir& operator=(const TempDir&) = delete;
	~TempDir() {
		std::error_code ignored;
		fs::remove_all(path, ignored);
	}
};

bool is_token(const std::string& s) {
	return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string file_text(const fs::path& file) {
	std::ifstream in(file, std::ios::binary);
	return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<std::string> names_in(const fs::path& dir) {
	std::vector<std::string> out;
	for (const auto& entry : fs::directory_iterator(dir)) out.push_back(entry.path().filename().string());
	return out;
}

#ifndef _WIN32
unsigned mode_of(const fs::path& file) {
	struct stat st {};
	REQUIRE(::stat(file.c_str(), &st) == 0);
	return static_cast<unsigned>(st.st_mode & 07777);
}
#endif

} // namespace

TEST_CASE("The first call creates the token and its directory, and later calls return the same token") {
	TempDir dir;
	fs::path file = dir.path / "SonicPortal" / "token";
	FileToken token(file);
	std::string first = token.read_or_create();
	CHECK(is_token(first));
	CHECK(file_text(file) == first + "\n");
	CHECK(token.read_or_create() == first);
	CHECK(FileToken(file).read_or_create() == first);
	CHECK(names_in(file.parent_path()) == std::vector<std::string>{"token"});
#ifndef _WIN32
	CHECK(mode_of(file) == 0600);
	CHECK(mode_of(file.parent_path()) == 0700);
#endif
}

TEST_CASE("Every call re-reads the file, so a replaced or deleted token is picked up") {
	TempDir dir;
	fs::path file = dir.path / "token";
	FileToken token(file);
	std::string first = token.read_or_create();

	std::string replaced(64, 'a');
	std::ofstream(file, std::ios::binary | std::ios::trunc) << replaced;
	CHECK(token.read_or_create() == replaced);

	fs::remove(file);
	std::string recreated = token.read_or_create();
	CHECK(is_token(recreated));
	CHECK(recreated != first);
	CHECK(recreated != replaced);
}

TEST_CASE("A token file that holds anything but a token throws instead of being replaced") {
	TempDir dir;
	fs::path file = dir.path / "token";
	for (const std::string& bad : std::vector<std::string>{"", "not a token", std::string(63, 'a'), std::string(64, 'A'), std::string(65, 'a')}) {
		INFO("contents: '" << bad << "'");
		std::ofstream(file, std::ios::binary | std::ios::trunc) << bad;
		CHECK_THROWS_AS(FileToken(file).read_or_create(), std::system_error);
		CHECK(file_text(file) == bad);
	}
}

TEST_CASE("Two tokens minted apart differ") {
	TempDir a, b;
	CHECK(FileToken(a.path / "token").read_or_create() != FileToken(b.path / "token").read_or_create());
}

#ifndef _WIN32

// Each round forks 4 creators that wait on one pipe, so they all call read_or_create at the same moment.
TEST_CASE("Processes creating the token at once end with one token, mode 0600, and no temp files") {
	constexpr int kRounds = 25, kCreators = 4;
	for (int round = 0; round < kRounds; ++round) {
		INFO("round " << round);
		TempDir dir;
		fs::path file = dir.path / "token";
		int go[2];
		REQUIRE(::pipe(go) == 0);
		std::vector<std::pair<pid_t, int>> creators;
		for (int i = 0; i < kCreators; ++i) {
			int out[2];
			REQUIRE(::pipe(out) == 0);
			pid_t child = ::fork();
			REQUIRE(child >= 0);
			if (child == 0) {
				::close(go[1]);
				::close(out[0]);
				char c;
				if (::read(go[0], &c, 1) != 0) ::_exit(2);   // returns 0 when the parent closes the pipe
				try {
					std::string t = FileToken(file).read_or_create();
					::_exit(::write(out[1], t.data(), t.size()) == static_cast<ssize_t>(t.size()) ? 0 : 3);
				} catch (...) {
					::_exit(1);
				}
			}
			::close(out[1]);
			creators.emplace_back(child, out[0]);
		}
		::close(go[0]);
		::close(go[1]);

		std::set<std::string> seen;
		for (auto [child, out] : creators) {
			std::string t(64, '\0');
			std::size_t got = 0;
			for (ssize_t n; got < t.size() && (n = ::read(out, t.data() + got, t.size() - got)) > 0;) got += static_cast<std::size_t>(n);
			::close(out);
			int status = 0;
			REQUIRE(::waitpid(child, &status, 0) == child);
			CHECK(WIFEXITED(status));
			CHECK(WEXITSTATUS(status) == 0);
			CHECK(got == t.size());
			seen.insert(t);
		}
		REQUIRE(seen.size() == 1);
		CHECK(is_token(*seen.begin()));
		CHECK(file_text(file) == *seen.begin() + "\n");
		CHECK(mode_of(file) == 0600);
		CHECK(names_in(dir.path) == std::vector<std::string>{"token"});
	}
}

TEST_CASE("The token file is 0600 even under a umask that clears the owner's write bit") {
	TempDir dir;
	mode_t saved = ::umask(0277);
	std::string t;
	try {
		t = FileToken(dir.path / "token").read_or_create();
	} catch (...) {
		::umask(saved);
		throw;
	}
	::umask(saved);
	CHECK(is_token(t));
	CHECK(mode_of(dir.path / "token") == 0600);
}

#endif

#if !defined(__APPLE__) && !defined(_WIN32)
TEST_CASE("On Linux the token lives under $XDG_CONFIG_HOME, which survives logout") {
	const char* saved = std::getenv("XDG_CONFIG_HOME");
	std::string previous = saved ? saved : "";
	::setenv("XDG_CONFIG_HOME", "/home/someone/.config-test", 1);
	fs::path path = user_token_path();
	if (saved) ::setenv("XDG_CONFIG_HOME", previous.c_str(), 1);
	else ::unsetenv("XDG_CONFIG_HOME");
	CHECK(path == fs::path("/home/someone/.config-test/sonic-portal/token"));
}
#endif

#ifdef __APPLE__
TEST_CASE("On macOS the token sits next to the discovery records") {
	fs::path path = user_token_path();
	CHECK(path.filename() == "token");
	CHECK(path.parent_path().filename() == "SonicPortal");
}
#endif
