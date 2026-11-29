#pragma once

#include "common/EventLog.h"

#include "sp/net/clock.h"
#include "sp/net/discovery.h"
#include "sp/net/token.h"
#include "sp/net/track_client.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace sp
{

// SP Track's net thread. It runs a TrackClient, which finds the hub, registers and reconnects, and it
// reads the track's state every 250 ms so a change reaches the hub as track_state. The audio thread
// never touches it. Nothing on the net thread can throw into the host: a token file it cannot read,
// or any other failure, becomes the link status and a line in the event log.
class TrackNet
{
public:
	// Runs on the net thread, so it must be safe to call while the host uses the processor.
	using ReadState = std::function<wire::TrackState()>;

	// Where discovery records and the token live. user() names the user's, and may throw.
	struct Files
	{
		std::filesystem::path discovery, token;
		static Files user();
	};

	// Starts the net thread. `files` empty means Files::user().
	TrackNet (EventLog&, const juce::AudioProcessor&, TrackUid, ReadState, std::optional<Files> files = std::nullopt);
	// Stops and joins the net thread. Any thread but the audio thread.
	~TrackNet();

	// What the track window will show. Any thread.
	net::LinkStatus status() const;

private:
	struct LogSink final : ports::AuditLog
	{
		explicit LogSink (EventLog& l) : log (l) {}
		void append (const std::string& jsonLine) override;
		EventLog& log;
	};

	void run();
	void show (const net::LinkStatus&);

	EventLog& log;
	LogSink sink { log };
	ReadState read;
	net::SteadyClock clock;
	std::unique_ptr<net::FileDiscoveryStore> discovery;
	std::unique_ptr<net::FileToken> token;
	std::unique_ptr<net::TrackClient> client;

	mutable std::mutex statusLock;
	net::LinkStatus shown;

	std::atomic<bool> stopping { false };
	std::thread thread;

	JUCE_DECLARE_NON_COPYABLE (TrackNet)
};

} // namespace sp
