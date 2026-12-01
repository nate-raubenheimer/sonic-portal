// SP Track's net thread with the real token file and discovery store in a temp directory. A corrupt
// token file must become the link status, and must never throw out of the net thread into the host.
// Builds into test-juce-track. Run it with `ctest --test-dir build -R juce.track`.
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

struct NoInbox final : sp::AgentInbox
{
	sp::wire::LayerAck layer_set (const sp::wire::LayerSet&) override { return {}; }
	void agent_enable (bool) override {}
	void hub_link (bool, sp::Millis) override {}
	void window_arm (const sp::WindowSpec&) override {}
	void window_cancel (sp::WindowId) override {}
	std::vector<sp::WindowReport> window_reports() override { return {}; }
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
	NoInbox inbox;
	sp::TrackNet net (log, *processor, inbox, [&] {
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
	NoInbox inbox;
	sp::TrackNet net (log, *processor, inbox, [] { return sp::wire::TrackState {}; },
					  sp::TrackNet::Files { dir.path / "discovery", dir.path / "token" });
	REQUIRE (reaches (net, sp::net::LinkPhase::Searching));
	CHECK (net.status().detail == "No project is open.");
	CHECK (fs::exists (dir.path / "token")); // the first attempt created it
}

TEST_CASE ("each track mints its own uid, and a loaded identity replaces it", "[track_net]")
{
	const std::unique_ptr<juce::AudioProcessor> processor (createPluginFilter());
	sp::EventLog log ("test", *processor);
	TempDir dir;
	NoInbox inbox;
	const sp::TrackNet::Files files { dir.path / "discovery", dir.path / "token" };
	sp::TrackNet one (log, *processor, inbox, [] { return sp::wire::TrackState {}; }, files);
	sp::TrackNet two (log, *processor, inbox, [] { return sp::wire::TrackState {}; }, files);
	CHECK (one.identity().uid != two.identity().uid);
	CHECK (one.identity().uid != sp::TrackUid {});
	CHECK (! one.identity().boundSession);

	sp::TrackNet::Identity loaded;
	loaded.uid.u.bytes.fill (0x42);
	loaded.boundSession = sp::SessionId {};
	loaded.boundSession->u.bytes.fill (0x17);
	one.setIdentity (loaded);
	CHECK (one.identity() == loaded);
	std::this_thread::sleep_for (std::chrono::milliseconds (600)); // the net thread applies it between turns
	CHECK (one.identity() == loaded);
}
