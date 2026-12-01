// TrackNet: the net thread's loop, identity hand-off and CPU log.
#include "track/TrackNet.h"

#include <chrono>
#include <exception>
#include <random>
#include <string>

#if JUCE_WINDOWS
	#include <process.h>
#else
	#include <unistd.h>
#endif

namespace sp
{
namespace
{

// A rename reaches the hub within one poll, well inside the 1 s the plan allows.
constexpr Millis statePoll { 250 };
// The net_cpu log window. verify/scenarios/track_connect.py idles for one whole window after a
// reconnect and checks NET_CPU_PCT over it, so a longer window lengthens that scenario.
constexpr Millis cpuLogEvery { 10000 };

wire::HostFamily familyOf (const juce::AudioProcessor& processor)
{
	const juce::String format (pluginFormat (processor));
	if (format == "au")
		return wire::HostFamily::Au;
	if (format == "clap")
		return wire::HostFamily::Clap;
	return wire::HostFamily::Vst3; // and test harnesses, which are no format
}

net::TrackClientConfig configFor (const juce::AudioProcessor& processor, TrackUid uid)
{
	net::TrackClientConfig config;
	config.hello.uid = uid;
#if JUCE_WINDOWS
	config.hello.pid = static_cast<std::uint32_t> (_getpid());
#else
	config.hello.pid = static_cast<std::uint32_t> (getpid());
	config.hello.parent_pid = static_cast<std::uint32_t> (getppid());
#endif
	config.hello.format = familyOf (processor);
	config.hello.plugin_version = JucePlugin_VersionString;
	config.seed = std::random_device {}();
	return config;
}

TrackUid mintUid()
{
	std::random_device random;
	TrackUid uid;
	for (auto& byte : uid.u.bytes)
		byte = static_cast<std::uint8_t> (random());
	return uid;
}

juce::DynamicObject::Ptr fields (std::initializer_list<std::pair<const char*, juce::var>> values)
{
	auto out = juce::DynamicObject::Ptr (new juce::DynamicObject());
	for (const auto& [name, value] : values)
		out->setProperty (name, value);
	return out;
}

} // namespace

TrackNet::Files TrackNet::Files::user()
{
	return { net::user_discovery_dir(), net::user_token_path() };
}

TrackNet::TrackNet (EventLog& eventLog, const juce::AudioProcessor& processor, AgentInbox& inbox, ReadState readState, std::optional<Files> files)
	: log (eventLog), read (std::move (readState)), current { mintUid(), std::nullopt }
{
	try
	{
		const auto where = files ? *files : Files::user();
		discovery = std::make_unique<net::FileDiscoveryStore> (where.discovery);
		token = std::make_unique<net::FileToken> (where.token);
		client = std::make_unique<net::TrackClient> (configFor (processor, current.uid), clock, *discovery, *token, inbox, sink);
	}
	catch (const std::exception& e)
	{
		// No home directory, so no token and no discovery: the track plays and never connects.
		log.write ("token_error", fields ({ { "why", juce::String (e.what()) } }));
		show ({ net::LinkPhase::NoToken, e.what(), std::nullopt, std::nullopt, 0 });
		return;
	}
	thread = std::thread ([this] { run(); });
}

TrackNet::~TrackNet()
{
	stopping = true;
	wake();
	if (thread.joinable())
		thread.join();
}

net::LinkStatus TrackNet::status() const
{
	const std::scoped_lock lock (statusLock);
	return shown;
}

void TrackNet::wake()
{
	if (client != nullptr)
		client->wake();
}

void TrackNet::show (const net::LinkStatus& now)
{
	const std::scoped_lock lock (statusLock);
	shown = now;
}

void TrackNet::setIdentity (const Identity& identity)
{
	{
		const std::scoped_lock lock (identityLock);
		current = identity;
		identityPending = true;
	}
	if (client != nullptr)
		client->wake();
}

TrackNet::Identity TrackNet::identity() const
{
	const std::scoped_lock lock (identityLock);
	return current;
}

// A pending identity goes to the client. Otherwise the client's binding, which a welcome may have
// set, becomes the one a save reads.
void TrackNet::syncIdentity()
{
	const std::scoped_lock lock (identityLock);
	if (identityPending)
		client->set_identity (current.uid, current.boundSession);
	else
		current.boundSession = client->bound_session();
	identityPending = false;
}

void TrackNet::run()
{
	auto windowStart = clock.now();
	auto cpuStart = net::thread_cpu_ms();
	while (! stopping.load())
	{
		try
		{
			syncIdentity();
			client->set_state (read());
			client->turn (statePoll);
			syncIdentity();
			show (client->status());
		}
		catch (const std::exception& e)
		{
			log.write ("net_error", fields ({ { "why", juce::String (e.what()) } }));
			// One poll's pause, so a failure that repeats every turn cannot spin the thread.
			std::this_thread::sleep_for (std::chrono::milliseconds (statePoll.v));
		}
		catch (...)
		{
			log.write ("net_error", fields ({ { "why", "unknown exception" } }));
			std::this_thread::sleep_for (std::chrono::milliseconds (statePoll.v));
		}

		// The net thread's own CPU, as a share of one core, for the perf check.
		const auto now = clock.now();
		const auto windowMs = now.v - windowStart.v;
		if (windowMs < cpuLogEvery.v)
			continue;
		const auto cpuMs = net::thread_cpu_ms() - cpuStart;
		log.write ("net_cpu", fields ({ { "window_ms", static_cast<juce::int64> (windowMs) }, { "cpu_ms", cpuMs }, { "core_pct", 100.0 * cpuMs / static_cast<double> (windowMs) }, { "phase", net::to_string (client->status().phase) } }));
		windowStart = now;
		cpuStart = net::thread_cpu_ms();
	}
}

// The client's JSON lines become event log lines, with "ev" as the event name.
void TrackNet::LogSink::append (const std::string& jsonLine)
{
	const auto parsed = juce::JSON::parse (juce::String::fromUTF8 (jsonLine.c_str()));
	auto* object = parsed.getDynamicObject();
	if (object == nullptr)
		return;
	const auto event = object->getProperty ("ev").toString();
	object->removeProperty ("ev");
	log.write (event.toRawUTF8(), object);
}

} // namespace sp
