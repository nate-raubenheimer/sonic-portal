// SP Track's net thread with the real token file and discovery store in a temp directory. A corrupt
// token file must become the link status, and must never throw out of the net thread into the host.
#include "track/TrackNet.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <thread>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace
{

namespace fs = std::filesystem;

struct TempDir
{
	fs::path path = fs::temp_directory_path() / ("sp-track-net-test-" + std::to_string (std::random_device {}()));
	TempDir() { fs::create_directories (path); }
	~TempDir() { fs::remove_all (path); }
};

// Polls the status for up to 3 s until it shows `want` with a reason.
bool reaches (const sp::TrackNet& net, sp::net::LinkPhase want)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (3);
	while (net.status().phase != want || net.status().detail.empty())
	{
		if (std::chrono::steady_clock::now() > deadline)
			return false;
		std::this_thread::sleep_for (std::chrono::milliseconds (10));
	}
	return true;
}

} // namespace

TEST_CASE ("a corrupt token file shows as the link status and the track keeps running", "[track_net]")
{
	const std::unique_ptr<juce::AudioProcessor> processor (createPluginFilter());
	sp::EventLog log ("test", *processor);
	TempDir dir;
	std::ofstream (dir.path / "token") << "not a token\n";

	std::atomic<int> reads { 0 };
	sp::TrackNet net (log, *processor, sp::TrackUid {}, [&] {
		++reads;
		return sp::wire::TrackState {};
	},
					  sp::TrackNet::Files { dir.path / "discovery", dir.path / "token" });

	REQUIRE (reaches (net, sp::net::LinkPhase::NoToken));
	CHECK (net.status().detail.find ("token") != std::string::npos);
	std::this_thread::sleep_for (std::chrono::milliseconds (300));
	CHECK (reads >= 2); // the net thread is still turning
	CHECK (net.status().phase == sp::net::LinkPhase::NoToken);
}

TEST_CASE ("with a good token and no hub, the track searches", "[track_net]")
{
	const std::unique_ptr<juce::AudioProcessor> processor (createPluginFilter());
	sp::EventLog log ("test", *processor);
	TempDir dir;
	sp::TrackNet net (log, *processor, sp::TrackUid {}, [] { return sp::wire::TrackState {}; },
					  sp::TrackNet::Files { dir.path / "discovery", dir.path / "token" });
	REQUIRE (reaches (net, sp::net::LinkPhase::Searching));
	CHECK (net.status().detail == "No project is open.");
	CHECK (fs::exists (dir.path / "token")); // the first attempt created it
}
