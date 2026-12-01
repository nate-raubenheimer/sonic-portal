#pragma once

// SP Track's link to the hub: a thread of its own around sp-net's TrackClient.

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
// reads the track's state every 250 ms so a change reaches the hub as track_state. The hub's commands
// go to the AgentInbox on this thread. It owns the track's identity: the uid it mints or a project
// loads, and the session a welcome binds it to. The audio thread never touches it. Nothing on the net
// thread can throw into the host: a token file it cannot read, or any other failure, becomes the link
// status and a line in the event log.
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

	// What a project saves so the track finds its hub again after a reload.
	struct Identity
	{
		TrackUid uid;
		std::optional<SessionId> boundSession;
		bool operator== (const Identity&) const = default;
	};

	// Mints a uid and starts the net thread. `files` empty means Files::user(). Message thread, from
	// the processor's constructor. When the files cannot be opened it logs token_error, sets the status
	// to NoToken and starts no thread: the track plays and never connects.
	TrackNet (EventLog&, const juce::AudioProcessor&, AgentInbox&, ReadState, std::optional<Files> files = std::nullopt);
	// Stops and joins the net thread. Any thread but the audio thread.
	~TrackNet();

	// What the track window will show. Any thread.
	net::LinkStatus status() const;

	// Makes the net thread turn now, so a window report goes out at once. Any thread.
	void wake();

	// Any thread. A new identity reaches the client between two turns, and goes out in the next hello.
	void setIdentity (const Identity&);
	Identity identity() const;

private:
	// Net thread. Turns the client's audit lines into event log lines.
	struct LogSink final : ports::AuditLog
	{
		explicit LogSink (EventLog& l) : log (l) {}
		void append (const std::string& jsonLine) override;
		EventLog& log;
	};

	void run(); // the net thread's loop
	void show (const net::LinkStatus&);
	void syncIdentity(); // net thread, between turns

	EventLog& log;
	LogSink sink { log };
	ReadState read;
	net::SteadyClock clock;
	std::unique_ptr<net::FileDiscoveryStore> discovery;
	std::unique_ptr<net::FileToken> token;
	std::unique_ptr<net::TrackClient> client;

	mutable std::mutex statusLock;
	net::LinkStatus shown;

	mutable std::mutex identityLock;
	Identity current;
	bool identityPending = false; // setIdentity ran and the client has not been told yet

	std::atomic<bool> stopping { false };
	std::thread thread;

	JUCE_DECLARE_NON_COPYABLE (TrackNet)
};

} // namespace sp
