// Sonic Portal probe plugin. THROWAWAY spike code (issues #1, #2, #3).
// One source, two targets: SP_IS_MASTER=1 (master bus, MCP server, IPC listener) or 0 (track).
// Every event is a JSON line in ~/Library/Logs/SonicPortalProbe/<pid>-<instance>.jsonl.
// All three IPC variants run at once so one host run yields a host x mechanism matrix:
//   tcp : master listens on 127.0.0.1:47810..47817 (first free), tracks scan that range
//   uds : master binds ~/Library/Caches/SonicPortalProbe/uds/m-<id>.sock, tracks scan the dir
//   shm : POSIX shm "/sp_probe_reg", fixed slot table claimed by CAS, seq-number ping/pong mailbox
// SP_PROBE_IPC (env) or ~/Library/Caches/SonicPortalProbe/ipc.txt can restrict to "tcp", "uds", "shm" (comma list).

#include <juce_audio_processors/juce_audio_processors.h>
#include <pluginterfaces/vst/ivstchannelcontextinfo.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <unistd.h>
#include <dirent.h>
#include <libproc.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <map>
#include <set>
#include <vector>
#include <string>

using namespace juce;

static constexpr int kTcpBase = 47810, kTcpCount = 8;
static constexpr int kMcpBase = 47900, kMcpCount = 10;

static int64 nowMs() { return (int64) Time::currentTimeMillis(); }

static String realHome()
{
    if (auto* pw = getpwuid (getuid())) return String (pw->pw_dir);
    return File::getSpecialLocation (File::userHomeDirectory).getFullPathName();
}

static File baseCacheDir() { return File (realHome()).getChildFile ("Library/Caches/SonicPortalProbe"); }

static String procName (int pid)
{
    char buf[PROC_PIDPATHINFO_MAXSIZE] = {};
    if (proc_pidpath (pid, buf, sizeof (buf)) > 0) return String (buf);
    return {};
}

static std::set<String> enabledVariants()
{
    String spec = SystemStats::getEnvironmentVariable ("SP_PROBE_IPC", {});
    if (spec.isEmpty())
    {
        auto f = baseCacheDir().getChildFile ("ipc.txt");
        if (f.existsAsFile()) spec = f.loadFileAsString().trim();
    }
    if (spec.isEmpty() || spec == "all") spec = "tcp,uds,shm";
    std::set<String> s;
    for (auto& t : StringArray::fromTokens (spec, ",", {})) s.insert (t.trim());
    return s;
}

//==============================================================================
struct JLog
{
    std::mutex m;
    File file;
    String id;

    void init (const String& instanceId)
    {
        id = instanceId;
        auto dir = File (realHome()).getChildFile ("Library/Logs/SonicPortalProbe");
        dir.createDirectory();
        file = dir.getChildFile (instanceId + ".jsonl");
    }

    void write (const String& ev, DynamicObject::Ptr o = nullptr)
    {
        if (o == nullptr) o = new DynamicObject();
        o->setProperty ("ts", nowMs());
        o->setProperty ("id", id);
        o->setProperty ("ev", ev);
        auto line = JSON::toString (var (o.get()), true) + "\n";
        std::lock_guard<std::mutex> l (m);
        file.appendText (line, false, false, nullptr);
    }
};

static DynamicObject::Ptr obj (std::initializer_list<std::pair<const char*, var>> kv)
{
    DynamicObject::Ptr o = new DynamicObject();
    for (auto& p : kv) o->setProperty (p.first, p.second);
    return o;
}

//==============================================================================
// Line-delimited JSON over a stream fd (TCP or UDS).
struct Conn
{
    int fd = -1;
    std::string inbuf;
    String peerId, variant;
    int64 lastSeen = 0;

    bool sendLine (const String& s)
    {
        auto line = s.toStdString() + "\n";
        const char* p = line.data();
        size_t left = line.size();
        while (left > 0)
        {
            auto n = ::send (fd, p, left, 0);
            if (n <= 0) { if (n < 0 && errno == EINTR) continue; return false; }
            p += n; left -= (size_t) n;
        }
        return true;
    }

    // returns false on EOF/error
    bool readLines (std::vector<var>& out)
    {
        char buf[4096];
        auto n = ::recv (fd, buf, sizeof (buf), 0);
        if (n <= 0) return false;
        inbuf.append (buf, (size_t) n);
        size_t pos;
        while ((pos = inbuf.find ('\n')) != std::string::npos)
        {
            auto line = inbuf.substr (0, pos);
            inbuf.erase (0, pos + 1);
            out.push_back (JSON::parse (String (line)));
        }
        return true;
    }

    void close() { if (fd >= 0) ::close (fd); fd = -1; }
};

static void setNonBlock (int fd, bool nb)
{
    int fl = fcntl (fd, F_GETFL, 0);
    fcntl (fd, F_SETFL, nb ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
}

static void noSigPipe (int fd) { int one = 1; setsockopt (fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof (one)); }

static int tcpListen (int port, int& errOut)
{
    int fd = ::socket (AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt (fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof (one)); // allow rebinding over TIME_WAIT, not over a live listener
    sockaddr_in a {};
    a.sin_family = AF_INET;
    a.sin_port = htons ((uint16_t) port);
    a.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
    if (::bind (fd, (sockaddr*) &a, sizeof (a)) != 0 || ::listen (fd, 16) != 0)
    {
        errOut = errno; ::close (fd); return -1;
    }
    noSigPipe (fd);
    return fd;
}

static int tcpConnect (int port)
{
    int fd = ::socket (AF_INET, SOCK_STREAM, 0);
    noSigPipe (fd);
    sockaddr_in a {};
    a.sin_family = AF_INET;
    a.sin_port = htons ((uint16_t) port);
    a.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
    setNonBlock (fd, true);
    int r = ::connect (fd, (sockaddr*) &a, sizeof (a));
    if (r != 0 && errno == EINPROGRESS)
    {
        pollfd p { fd, POLLOUT, 0 };
        if (::poll (&p, 1, 200) == 1)
        {
            int err = 0; socklen_t len = sizeof (err);
            getsockopt (fd, SOL_SOCKET, SO_ERROR, &err, &len);
            r = err == 0 ? 0 : -1;
        }
        else r = -1;
    }
    if (r != 0) { ::close (fd); return -1; }
    setNonBlock (fd, false);
    int one = 1; setsockopt (fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof (one));
    return fd;
}

static int udsListen (const String& path, int& errOut)
{
    int fd = ::socket (AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a {};
    a.sun_family = AF_UNIX;
    auto p = path.toStdString();
    if (p.size() >= sizeof (a.sun_path)) { errOut = ENAMETOOLONG; ::close (fd); return -1; }
    strncpy (a.sun_path, p.c_str(), sizeof (a.sun_path) - 1);
    ::unlink (p.c_str());
    if (::bind (fd, (sockaddr*) &a, sizeof (a)) != 0 || ::listen (fd, 16) != 0)
    {
        errOut = errno; ::close (fd); return -1;
    }
    noSigPipe (fd);
    return fd;
}

static int udsConnect (const String& path)
{
    int fd = ::socket (AF_UNIX, SOCK_STREAM, 0);
    noSigPipe (fd);
    sockaddr_un a {};
    a.sun_family = AF_UNIX;
    strncpy (a.sun_path, path.toRawUTF8(), sizeof (a.sun_path) - 1);
    if (::connect (fd, (sockaddr*) &a, sizeof (a)) != 0) { ::close (fd); return -1; }
    return fd;
}

//==============================================================================
// Shared-memory registry. Fixed layout, lock-free slot claim by CAS.
struct ShmSlot
{
    std::atomic<uint32_t> state;     // 0 free, 1 claiming, 2 live
    std::atomic<uint32_t> role;      // 1 master, 2 track
    std::atomic<int32_t>  pid;
    std::atomic<uint64_t> heartbeatMs;
    std::atomic<uint32_t> pingSeq;   // written by master
    std::atomic<uint32_t> pongSeq;   // written by track (echo of pingSeq)
    std::atomic<uint32_t> nameSeq;   // seqlock for name/id
    char id[48];
    char name[64];
};

struct ShmRegistry
{
    std::atomic<uint32_t> magic;
    std::atomic<uint32_t> version;
    ShmSlot slots[64];
};

static constexpr uint32_t kShmMagic = 0x53505231; // 'SPR1'

struct Shm
{
    ShmRegistry* reg = nullptr;
    int slot = -1;
    String error;

    bool open()
    {
        int fd = shm_open ("/sp_probe_reg", O_CREAT | O_RDWR, 0600);
        if (fd < 0) { error = "shm_open errno " + String (errno) + " " + String (strerror (errno)); return false; }
        struct stat st {};
        fstat (fd, &st);
        if (st.st_size < (off_t) sizeof (ShmRegistry))
        {
            if (ftruncate (fd, sizeof (ShmRegistry)) != 0)
            {
                fstat (fd, &st);
                if (st.st_size < (off_t) sizeof (ShmRegistry)) { error = "ftruncate errno " + String (errno); ::close (fd); return false; }
            }
        }
        auto* p = mmap (nullptr, sizeof (ShmRegistry), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close (fd);
        if (p == MAP_FAILED) { error = "mmap errno " + String (errno); return false; }
        reg = (ShmRegistry*) p;
        uint32_t expected = 0;
        reg->magic.compare_exchange_strong (expected, kShmMagic);
        return true;
    }

    bool claim (uint32_t role, const String& id, const String& name)
    {
        for (int i = 0; i < 64; ++i)
        {
            uint32_t exp = 0;
            auto& s = reg->slots[i];
            if (s.state.compare_exchange_strong (exp, 1))
            {
                s.role = role;
                s.pid = (int32_t) getpid();
                s.heartbeatMs = (uint64_t) nowMs();
                s.pingSeq = 0; s.pongSeq = 0;
                setName (i, id, name);
                s.state.store (2, std::memory_order_release);
                slot = i;
                return true;
            }
        }
        error = "no free slot";
        return false;
    }

    void setName (int i, const String& id, const String& name)
    {
        auto& s = reg->slots[i];
        s.nameSeq.fetch_add (1);
        strncpy (s.id, id.toRawUTF8(), sizeof (s.id) - 1);
        strncpy (s.name, name.toRawUTF8(), sizeof (s.name) - 1);
        s.nameSeq.fetch_add (1);
    }

    void release()
    {
        if (reg != nullptr && slot >= 0) reg->slots[slot].state.store (0);
        if (reg != nullptr) munmap (reg, sizeof (ShmRegistry));
        reg = nullptr; slot = -1;
    }
};

//==============================================================================
struct PlayheadSnap
{
    bool valid = false;
    double bpm = 0, ppq = 0, barStart = 0, loopStart = 0, loopEnd = 0;
    int tsNum = 0, tsDen = 0;
    bool playing = false, recording = false, looping = false, hasLoop = false, hasBpm = false, hasPpq = false, hasBar = false, hasSig = false;
    int64 timeSamples = 0, barCount = -1;
    bool hasHostTime = false;
    int blockSize = 0;
};

struct TrackRecord
{
    String id, name, variant, proc;
    int pid = 0;
    int64 regAt = 0, lastSeen = 0;
    var state;
    int pongs = 0;
    double lastRttMs = -1;
};

//==============================================================================
class ProbeProcessor final : public AudioProcessor
{
public:
    ProbeProcessor()
        : AudioProcessor (BusesProperties().withInput ("In", AudioChannelSet::stereo(), true)
                                           .withOutput ("Out", AudioChannelSet::stereo(), true))
    {
        static std::atomic<int> counter { 0 };
        instanceNo = ++counter;
        // Every bundle AND every format binary has its own statics, so the counter alone collides in one process.
        const char* fmt = wrapperType == wrapperType_VST3 ? "v" : wrapperType == wrapperType_AudioUnit ? "a" : "c";
        instanceId = String (getpid()) + (isMaster ? "-m" : "-t") + fmt + String (instanceNo);
        log.init (instanceId);
        variants = enabledVariants();

        String vlist;
        for (auto& v : variants) vlist << v << ",";
        log.write ("construct", obj ({ { "role", isMaster ? "master" : "track" },
                                       { "pid", (int) getpid() }, { "ppid", (int) getppid() },
                                       { "proc", procName (getpid()) }, { "parentProc", procName (getppid()) },
                                       { "host", String (PluginHostType().getHostDescription()) },
                                       { "hostPath", PluginHostType::getHostPath() },
                                       { "wrapper", String (AudioProcessor::getWrapperTypeDescription (wrapperType)) },
                                       { "sandbox", SystemStats::getEnvironmentVariable ("APP_SANDBOX_CONTAINER_ID", {}) },
                                       { "home", File::getSpecialLocation (File::userHomeDirectory).getFullPathName() },
                                       { "variants", vlist } }));

        running = true;
        ipcThread = std::thread ([this] { isMaster ? masterLoop() : trackLoop(); });
        if (isMaster) mcpThread = std::thread ([this] { mcpLoop(); });
    }

    ~ProbeProcessor() override
    {
        auto t0 = nowMs();
        running = false;
        if (ipcThread.joinable()) ipcThread.join();
        if (mcpThread.joinable()) mcpThread.join();
        log.write ("destruct", obj ({ { "shutdownMs", (int) (nowMs() - t0) }, { "mcpPort", mcpPort.load() } }));
    }

    //==========================================================================
    void prepareToPlay (double sr, int maxBlock) override
    {
        log.write ("prepare", obj ({ { "sampleRate", sr }, { "maxBlock", maxBlock },
                                     { "inCh", getTotalNumInputChannels() }, { "outCh", getTotalNumOutputChannels() },
                                     { "nonRealtime", isNonRealtime() } }));
        minBlockSeen = INT_MAX; maxBlockSeen = 0;
    }

    void releaseResources() override { log.write ("release"); }

    void processBlock (AudioBuffer<float>& buffer, MidiBuffer&) override
    {
        const int n = buffer.getNumSamples();
        blocks.fetch_add (1, std::memory_order_relaxed);
        if (n < minBlockSeen) minBlockSeen = n;
        if (n > maxBlockSeen) maxBlockSeen = n;

        PlayheadSnap s;
        s.blockSize = n;
        if (auto* ph = getPlayHead())
        {
            if (auto pos = ph->getPosition())
            {
                s.valid = true;
                if (auto v = pos->getBpm()) { s.bpm = *v; s.hasBpm = true; }
                if (auto v = pos->getPpqPosition()) { s.ppq = *v; s.hasPpq = true; }
                if (auto v = pos->getPpqPositionOfLastBarStart()) { s.barStart = *v; s.hasBar = true; }
                if (auto v = pos->getTimeSignature()) { s.tsNum = v->numerator; s.tsDen = v->denominator; s.hasSig = true; }
                if (auto v = pos->getLoopPoints()) { s.loopStart = v->ppqStart; s.loopEnd = v->ppqEnd; s.hasLoop = true; }
                if (auto v = pos->getTimeInSamples()) s.timeSamples = *v;
                if (auto v = pos->getBarCount()) s.barCount = *v;
                s.hasHostTime = pos->getHostTimeNs().hasValue();
                s.playing = pos->getIsPlaying();
                s.recording = pos->getIsRecording();
                s.looping = pos->getIsLooping();
            }
        }
        if (snapLock.try_lock()) { snap = s; snapLock.unlock(); }
        // pass audio through untouched
    }

    void updateTrackProperties (const TrackProperties& p) override
    {
        {
            std::lock_guard<std::mutex> l (nameLock);
            if (p.name) trackName = *p.name;
            if (p.colourARGB) trackColour = (int64) *p.colourARGB;
        }
        nameDirty = true;
        log.write ("track_properties", obj ({ { "name", p.name ? var (*p.name) : var() },
                                              { "colourARGB", p.colourARGB ? var (String::toHexString ((int) *p.colourARGB)) : var() },
                                              { "messageThread", MessageManager::getInstanceWithoutCreating() != nullptr
                                                                   && MessageManager::getInstance()->isThisTheMessageThread() } }));
    }

    // Called from the patched JUCE VST3 wrapper with the raw IInfoListener attribute list.
    void channelContext (Steinberg::Vst::IAttributeList* list)
    {
        using namespace Steinberg;
        namespace CC = Steinberg::Vst::ChannelContext;
        auto getStr = [&] (const char* key) -> var
        {
            Vst::String128 s {};
            if (list->getString (key, s, sizeof (s)) == kResultTrue)
                return String (CharPointer_UTF16 ((const CharPointer_UTF16::CharType*) s));
            return {};
        };
        auto getInt = [&] (const char* key) -> var
        {
            int64 v = 0;
            if (list->getInt (key, v) == kResultTrue) return var ((int64) v);
            return {};
        };
        log.write ("vst3_channel_context", obj ({ { "uid", getStr (CC::kChannelUIDKey) },
                                                  { "name", getStr (CC::kChannelNameKey) },
                                                  { "index", getInt (CC::kChannelIndexKey) },
                                                  { "namespace", getStr (CC::kChannelIndexNamespaceKey) },
                                                  { "namespaceOrder", getInt (CC::kChannelIndexNamespaceOrderKey) },
                                                  { "pluginLocation", getStr (CC::kChannelPluginLocationKey) },
                                                  { "colour", getInt (CC::kChannelColorKey) } }));
    }

    void clapTrackInfo (unsigned long long f, const char* name)
    {
        // CLAP_TRACK_INFO_HAS_TRACK_NAME 1, HAS_TRACK_COLOR 2, HAS_AUDIO_CHANNEL 4, IS_FOR_RETURN_TRACK 8, IS_FOR_BUS 16, IS_FOR_MASTER 32
        log.write ("clap_track_info", obj ({ { "flags", (int64) f }, { "name", String (CharPointer_UTF8 (name)) },
                                             { "hasName", (f & 1) != 0 }, { "hasColour", (f & 2) != 0 }, { "hasChannels", (f & 4) != 0 },
                                             { "isReturn", (f & 8) != 0 }, { "isBus", (f & 16) != 0 }, { "isMaster", (f & 32) != 0 } }));
    }

    //==========================================================================
    AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    const String getName() const override { return isMaster ? "SP Probe Master" : "SP Probe Track"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const String getProgramName (int) override { return {}; }
    void changeProgramName (int, const String&) override {}
    void getStateInformation (MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    //==========================================================================
    // Background playhead logging, shared by both roles.
    PlayheadSnap lastLogged;
    int64 lastTick = 0;

    var snapVar (const PlayheadSnap& s)
    {
        return var (obj ({ { "valid", s.valid }, { "bpm", s.hasBpm ? var (s.bpm) : var() },
                           { "ppq", s.hasPpq ? var (s.ppq) : var() }, { "barStart", s.hasBar ? var (s.barStart) : var() },
                           { "sig", s.hasSig ? var (String (s.tsNum) + "/" + String (s.tsDen)) : var() },
                           { "playing", s.playing }, { "recording", s.recording }, { "looping", s.looping },
                           { "loopStart", s.hasLoop ? var (s.loopStart) : var() }, { "loopEnd", s.hasLoop ? var (s.loopEnd) : var() },
                           { "timeSamples", s.timeSamples }, { "barCount", s.barCount }, { "hostTime", s.hasHostTime },
                           { "block", s.blockSize } }).get());
    }

    void pollPlayhead()
    {
        PlayheadSnap s;
        { std::lock_guard<std::mutex> l (snapLock); s = snap; }
        if (! s.valid && blocks.load() == 0) return;
        bool changed = s.playing != lastLogged.playing || s.looping != lastLogged.looping || s.recording != lastLogged.recording
                    || s.bpm != lastLogged.bpm || s.tsNum != lastLogged.tsNum || s.hasLoop != lastLogged.hasLoop
                    || s.loopStart != lastLogged.loopStart || s.loopEnd != lastLogged.loopEnd || s.valid != lastLogged.valid;
        auto t = nowMs();
        if (changed || (s.playing && t - lastTick > 2000) || (t - lastTick > 10000))
        {
            auto o = obj ({ { "changed", changed }, { "blocks", (int64) blocks.load() },
                            { "minBlock", minBlockSeen == INT_MAX ? 0 : minBlockSeen.load() }, { "maxBlock", maxBlockSeen.load() } });
            o->setProperty ("ph", snapVar (s));
            log.write ("playhead", o);
            lastLogged = s;
            lastTick = t;
        }
    }

    String currentName() { std::lock_guard<std::mutex> l (nameLock); return trackName; }

    //==========================================================================
    // MASTER: IPC listeners on all enabled variants, single poll loop.
    void masterLoop()
    {
        std::vector<int> listenFds;
        std::map<int, String> listenVariant;
        String udsPath;

        if (variants.count ("tcp"))
        {
            for (int i = 0; i < kTcpCount; ++i)
            {
                int err = 0;
                int fd = tcpListen (kTcpBase + i, err);
                if (fd >= 0) { listenFds.push_back (fd); listenVariant[fd] = "tcp"; log.write ("ipc_listen", obj ({ { "variant", "tcp" }, { "port", kTcpBase + i } })); break; }
                log.write ("ipc_listen_busy", obj ({ { "variant", "tcp" }, { "port", kTcpBase + i }, { "errno", err } }));
            }
        }
        if (variants.count ("uds"))
        {
            auto dir = baseCacheDir().getChildFile ("uds");
            dir.createDirectory();
            udsPath = dir.getChildFile ("m-" + instanceId + ".sock").getFullPathName();
            int err = 0;
            int fd = udsListen (udsPath, err);
            if (fd >= 0) { listenFds.push_back (fd); listenVariant[fd] = "uds"; log.write ("ipc_listen", obj ({ { "variant", "uds" }, { "path", udsPath } })); }
            else { log.write ("ipc_error", obj ({ { "variant", "uds" }, { "op", "listen" }, { "errno", err }, { "path", udsPath } })); udsPath = {}; }
        }
        Shm shm;
        bool shmOk = false;
        if (variants.count ("shm"))
        {
            shmOk = shm.open() && shm.claim (1, instanceId, "master");
            log.write (shmOk ? "ipc_listen" : "ipc_error", obj ({ { "variant", "shm" }, { "slot", shm.slot }, { "error", shm.error } }));
        }

        std::vector<std::unique_ptr<Conn>> conns;
        std::map<String, std::set<int>> shmSeen; // track id -> nothing, just dedupe
        int64 lastPing = 0;
        uint32_t pingSeq = 0;
        std::map<int, uint32_t> shmLastPong;

        while (running)
        {
            std::vector<pollfd> pfds;
            for (auto fd : listenFds) pfds.push_back ({ fd, POLLIN, 0 });
            for (auto& c : conns) pfds.push_back ({ c->fd, POLLIN, 0 });
            ::poll (pfds.data(), (nfds_t) pfds.size(), 100);

            size_t k = 0;
            for (; k < listenFds.size(); ++k)
            {
                if (pfds[k].revents & POLLIN)
                {
                    int cfd = ::accept (pfds[k].fd, nullptr, nullptr);
                    if (cfd >= 0)
                    {
                        noSigPipe (cfd);
                        auto c = std::make_unique<Conn>();
                        c->fd = cfd; c->variant = listenVariant[pfds[k].fd]; c->lastSeen = nowMs();
                        log.write ("ipc_accept", obj ({ { "variant", c->variant } }));
                        conns.push_back (std::move (c));
                    }
                }
            }
            for (size_t i = 0; i < conns.size(); ++i)
            {
                auto& pf = pfds[listenFds.size() + i];
                if (! (pf.revents & (POLLIN | POLLHUP | POLLERR))) continue;
                auto& c = *conns[i];
                std::vector<var> msgs;
                if (! c.readLines (msgs))
                {
                    log.write ("ipc_disconnect", obj ({ { "variant", c.variant }, { "peer", c.peerId } }));
                    removeTrack (c.variant, c.peerId);
                    c.close();
                    continue;
                }
                for (auto& m : msgs) handleTrackMsg (c, m);
            }
            conns.erase (std::remove_if (conns.begin(), conns.end(), [] (auto& c) { return c->fd < 0; }), conns.end());

            auto t = nowMs();
            if (t - lastPing >= 1000)
            {
                lastPing = t;
                ++pingSeq;
                for (auto& c : conns)
                    if (c->peerId.isNotEmpty())
                        c->sendLine (JSON::toString (var (obj ({ { "t", "ping" }, { "seq", (int) pingSeq }, { "ts", t } }).get()), true));
                if (shmOk) masterShmScan (shm, shmLastPong);
                pollPlayhead();
            }
        }

        for (auto& c : conns) c->close();
        for (auto fd : listenFds) ::close (fd);
        if (udsPath.isNotEmpty()) ::unlink (udsPath.toRawUTF8());
        shm.release();
        log.write ("ipc_stopped");
    }

    void masterShmScan (Shm& shm, std::map<int, uint32_t>& lastPong)
    {
        auto t = (uint64_t) nowMs();
        for (int i = 0; i < 64; ++i)
        {
            auto& s = shm.reg->slots[i];
            if (s.state.load (std::memory_order_acquire) != 2 || s.role.load() != 2) continue;
            String id (s.id, sizeof (s.id));
            id = String (id.toRawUTF8());
            auto hb = s.heartbeatMs.load();
            if (t > hb && t - hb > 5000)
            {
                // stale slot (track process died without releasing): reclaim
                uint32_t exp = 2;
                if (s.state.compare_exchange_strong (exp, 0))
                    log.write ("ipc_shm_reclaim", obj ({ { "slot", i }, { "peer", id }, { "staleMs", (int64) (t - hb) } }));
                removeTrack ("shm", id);
                continue;
            }
            auto pong = s.pongSeq.load();
            bool isNew = false;
            {
                std::lock_guard<std::mutex> l (tracksLock);
                auto key = "shm|" + id;
                isNew = tracks.find (key) == tracks.end();
                auto& r = tracks[key];
                if (isNew) { r.id = id; r.variant = "shm"; r.pid = s.pid.load(); r.regAt = nowMs(); }
                r.name = String (CharPointer_UTF8 (s.name));
                r.lastSeen = (int64) hb;
                if (pong != lastPong[i] && pong != 0) r.pongs++;
            }
            if (isNew) log.write ("ipc_register", obj ({ { "variant", "shm" }, { "peer", id }, { "slot", i }, { "peerPid", s.pid.load() }, { "count", countTracks ("shm") } }));
            if (pong != lastPong[i] && pong != 0 && (pong == 1 || pong % 10 == 0))
                log.write ("ipc_pong", obj ({ { "variant", "shm" }, { "peer", id }, { "seq", (int) pong } }));
            lastPong[i] = pong;
            s.pingSeq.fetch_add (1);
        }
    }

    void handleTrackMsg (Conn& c, const var& m)
    {
        auto t = m["t"].toString();
        c.lastSeen = nowMs();
        if (t == "reg")
        {
            c.peerId = m["id"].toString();
            {
                std::lock_guard<std::mutex> l (tracksLock);
                auto& r = tracks[c.variant + "|" + c.peerId];
                r.id = c.peerId; r.variant = c.variant; r.pid = (int) m["pid"]; r.proc = m["proc"].toString();
                r.name = m["name"].toString(); r.regAt = nowMs(); r.lastSeen = r.regAt;
            }
            c.sendLine (JSON::toString (var (obj ({ { "t", "ack" }, { "master", instanceId }, { "mcpPort", mcpPort.load() } }).get()), true));
            log.write ("ipc_register", obj ({ { "variant", c.variant }, { "peer", c.peerId }, { "peerPid", m["pid"] },
                                              { "peerProc", m["proc"] }, { "name", m["name"] }, { "count", countTracks (c.variant) } }));
        }
        else if (t == "pong")
        {
            double rtt = (double) (nowMs() - (int64) m["ts"]);
            int seq = (int) m["seq"];
            {
                std::lock_guard<std::mutex> l (tracksLock);
                auto& r = tracks[c.variant + "|" + c.peerId];
                r.pongs++; r.lastRttMs = rtt; r.lastSeen = nowMs();
            }
            if (seq == 1 || seq % 10 == 0)
                log.write ("ipc_pong", obj ({ { "variant", c.variant }, { "peer", c.peerId }, { "seq", seq }, { "rttMs", rtt } }));
        }
        else if (t == "state")
        {
            std::lock_guard<std::mutex> l (tracksLock);
            auto& r = tracks[c.variant + "|" + c.peerId];
            r.state = m["state"]; r.name = m["name"].toString(); r.lastSeen = nowMs();
        }
    }

    void removeTrack (const String& variant, const String& peer)
    {
        if (peer.isEmpty()) return;
        { std::lock_guard<std::mutex> l (tracksLock); tracks.erase (variant + "|" + peer); }
        log.write ("ipc_unregister", obj ({ { "variant", variant }, { "peer", peer }, { "count", countTracks (variant) } }));
    }

    int countTracks (const String& variant)
    {
        std::lock_guard<std::mutex> l (tracksLock);
        int n = 0;
        for (auto& [k, r] : tracks) if (r.variant == variant) ++n;
        return n;
    }

    //==========================================================================
    // TRACK: keep one connection per variant to the first master found.
    void trackLoop()
    {
        Conn tcp, uds;
        tcp.variant = "tcp"; uds.variant = "uds";
        Shm shm;
        bool shmOk = false;
        int64 lastTry = 0, lastState = 0, lastPollPh = 0;
        uint32_t lastPing = 0;
        std::map<String, int> failCounts;
        bool shmTried = false;

        auto reg = [&] (Conn& c)
        {
            c.sendLine (JSON::toString (var (obj ({ { "t", "reg" }, { "id", instanceId }, { "pid", (int) getpid() },
                                                    { "proc", procName (getpid()) }, { "name", currentName() } }).get()), true));
        };

        while (running)
        {
            auto t = nowMs();
            if (t - lastTry >= 1000)
            {
                lastTry = t;
                if (variants.count ("tcp") && tcp.fd < 0)
                {
                    for (int i = 0; i < kTcpCount && tcp.fd < 0; ++i)
                    {
                        int fd = tcpConnect (kTcpBase + i);
                        if (fd >= 0) { tcp.fd = fd; tcp.inbuf.clear(); log.write ("ipc_connect", obj ({ { "variant", "tcp" }, { "port", kTcpBase + i } })); reg (tcp); }
                    }
                    if (tcp.fd < 0 && (failCounts["tcp"]++ % 10) == 0) log.write ("ipc_connect_fail", obj ({ { "variant", "tcp" }, { "attempt", failCounts["tcp"] } }));
                }
                if (variants.count ("uds") && uds.fd < 0)
                {
                    auto dir = baseCacheDir().getChildFile ("uds");
                    String tried;
                    // juce::File::findChildFiles skips socket files, so list the dir by hand
                    StringArray socks;
                    if (auto* d = opendir (dir.getFullPathName().toRawUTF8()))
                    {
                        while (auto* de = readdir (d))
                            if (String (de->d_name).startsWith ("m-") && String (de->d_name).endsWith (".sock")) socks.add (dir.getChildFile (de->d_name).getFullPathName());
                        closedir (d);
                    }
                    for (auto& path : socks)
                    {
                        int fd = udsConnect (path);
                        if (fd >= 0) { uds.fd = fd; uds.inbuf.clear(); log.write ("ipc_connect", obj ({ { "variant", "uds" }, { "path", path } })); reg (uds); break; }
                        tried << path.fromLastOccurrenceOf ("/", false, false) << "(errno " << errno << ") ";
                    }
                    if (uds.fd < 0 && (failCounts["uds"]++ % 10) == 0) log.write ("ipc_connect_fail", obj ({ { "variant", "uds" }, { "attempt", failCounts["uds"] }, { "tried", tried } }));
                }
                if (variants.count ("shm") && ! shmTried)
                {
                    shmTried = true;
                    shmOk = shm.open() && shm.claim (2, instanceId, currentName());
                    log.write (shmOk ? "ipc_connect" : "ipc_error", obj ({ { "variant", "shm" }, { "slot", shm.slot }, { "error", shm.error } }));
                }
            }

            if (shmOk)
            {
                auto& s = shm.reg->slots[shm.slot];
                s.heartbeatMs = (uint64_t) t;
                auto ping = s.pingSeq.load();
                if (ping != lastPing) { s.pongSeq.store (ping); lastPing = ping; }
                if (nameDirty.exchange (false)) { shm.setName (shm.slot, instanceId, currentName()); nameDirtyForSockets = true; }
            }
            else if (nameDirty.exchange (false)) nameDirtyForSockets = true;

            if (nameDirtyForSockets.exchange (false))
            {
                // re-register so the master learns the name
                if (tcp.fd >= 0) reg (tcp);
                if (uds.fd >= 0) reg (uds);
            }

            std::vector<pollfd> pfds;
            std::vector<Conn*> cs;
            for (auto* c : { &tcp, &uds }) if (c->fd >= 0) { pfds.push_back ({ c->fd, POLLIN, 0 }); cs.push_back (c); }
            if (pfds.empty()) Thread::sleep (100);
            else ::poll (pfds.data(), (nfds_t) pfds.size(), 100);

            for (size_t i = 0; i < pfds.size(); ++i)
            {
                if (! (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                auto& c = *cs[i];
                std::vector<var> msgs;
                if (! c.readLines (msgs)) { log.write ("ipc_disconnect", obj ({ { "variant", c.variant } })); c.close(); continue; }
                for (auto& m : msgs)
                {
                    auto ty = m["t"].toString();
                    if (ty == "ack") log.write ("ipc_ack", obj ({ { "variant", c.variant }, { "master", m["master"] }, { "mcpPort", m["mcpPort"] } }));
                    else if (ty == "ping") c.sendLine (JSON::toString (var (obj ({ { "t", "pong" }, { "seq", m["seq"] }, { "ts", m["ts"] } }).get()), true));
                }
            }

            if (t - lastState >= 1000)
            {
                lastState = t;
                PlayheadSnap s;
                { std::lock_guard<std::mutex> l (snapLock); s = snap; }
                auto msg = JSON::toString (var (obj ({ { "t", "state" }, { "name", currentName() }, { "state", snapVar (s) } }).get()), true);
                for (auto* c : { &tcp, &uds }) if (c->fd >= 0) c->sendLine (msg);
            }
            if (t - lastPollPh >= 500) { lastPollPh = t; pollPlayhead(); }
        }
        tcp.close(); uds.close(); shm.release();
        log.write ("ipc_stopped");
    }

    //==========================================================================
    // MASTER: minimal MCP server, streamable HTTP transport, JSON responses only (no SSE).
    void mcpLoop()
    {
        int lfd = -1;
        for (int i = 0; i < kMcpCount && running; ++i)
        {
            int err = 0;
            lfd = tcpListen (kMcpBase + i, err);
            if (lfd >= 0) { mcpPort = kMcpBase + i; break; }
            log.write ("mcp_port_busy", obj ({ { "port", kMcpBase + i }, { "errno", err } }));
        }
        if (lfd < 0) { log.write ("mcp_error", obj ({ { "error", "no free port" } })); return; }
        auto disc = baseCacheDir().getChildFile ("mcp").getChildFile (instanceId + ".json");
        disc.getParentDirectory().createDirectory();
        disc.replaceWithText (JSON::toString (var (obj ({ { "url", "http://127.0.0.1:" + String (mcpPort.load()) + "/mcp" }, { "pid", (int) getpid() } }).get())));
        log.write ("mcp_listen", obj ({ { "port", mcpPort.load() }, { "url", "http://127.0.0.1:" + String (mcpPort.load()) + "/mcp" } }));

        while (running)
        {
            pollfd p { lfd, POLLIN, 0 };
            if (::poll (&p, 1, 100) != 1) continue;
            int cfd = ::accept (lfd, nullptr, nullptr);
            if (cfd < 0) continue;
            noSigPipe (cfd);
            handleHttp (cfd);
            ::close (cfd);
        }
        ::close (lfd);
        disc.deleteFile();
        log.write ("mcp_stopped", obj ({ { "port", mcpPort.load() } }));
    }

    void handleHttp (int fd)
    {
        // read headers + body (blocking with a short timeout)
        timeval tv { 2, 0 };
        setsockopt (fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof (tv));
        std::string req;
        char buf[8192];
        size_t headerEnd = std::string::npos;
        size_t contentLength = 0;
        while (true)
        {
            auto n = ::recv (fd, buf, sizeof (buf), 0);
            if (n <= 0) return;
            req.append (buf, (size_t) n);
            if (headerEnd == std::string::npos && (headerEnd = req.find ("\r\n\r\n")) != std::string::npos)
            {
                auto hdr = String (req.substr (0, headerEnd)).toLowerCase();
                auto idx = hdr.indexOf ("content-length:");
                if (idx >= 0) contentLength = (size_t) hdr.substring (idx + 15).upToFirstOccurrenceOf ("\r", false, false).trim().getLargeIntValue();
            }
            if (headerEnd != std::string::npos && req.size() >= headerEnd + 4 + contentLength) break;
        }
        auto head = String (req.substr (0, headerEnd));
        auto body = String (req.substr (headerEnd + 4, contentLength));
        auto lines = StringArray::fromLines (head);
        auto reqLine = lines[0];
        auto method = reqLine.upToFirstOccurrenceOf (" ", false, false);
        auto path = reqLine.fromFirstOccurrenceOf (" ", false, false).upToFirstOccurrenceOf (" ", false, false);
        auto header = [&] (const String& name) -> String
        {
            for (auto& l : lines)
                if (l.startsWithIgnoreCase (name + ":")) return l.fromFirstOccurrenceOf (":", false, false).trim();
            return {};
        };

        auto reply = [&] (int code, const String& status, const String& ctype, const String& payload, const String& extra = {})
        {
            String r;
            r << "HTTP/1.1 " << code << " " << status << "\r\n";
            if (ctype.isNotEmpty()) r << "Content-Type: " << ctype << "\r\n";
            r << "Content-Length: " << (int) payload.getNumBytesAsUTF8() << "\r\nConnection: close\r\n" << extra << "\r\n" << payload;
            auto s = r.toStdString();
            ::send (fd, s.data(), s.size(), 0);
        };

        auto origin = header ("Origin");
        if (origin.isNotEmpty() && ! (origin.contains ("://127.0.0.1") || origin.contains ("://localhost")))
        {
            log.write ("mcp_http", obj ({ { "method", method }, { "rejected", "origin" }, { "origin", origin } }));
            return reply (403, "Forbidden", "text/plain", "bad origin");
        }
        if (! path.startsWith ("/mcp"))
            return reply (404, "Not Found", "text/plain", "not found");
        if (method == "GET")
        {
            log.write ("mcp_http", obj ({ { "method", "GET" }, { "status", 405 } }));
            return reply (405, "Method Not Allowed", "text/plain", "no SSE stream", "Allow: POST\r\n");
        }
        if (method == "DELETE")
        {
            // stateless server (MCP 2026-07-28): no sessions to delete
            log.write ("mcp_http", obj ({ { "method", "DELETE" }, { "status", 405 }, { "session", header ("Mcp-Session-Id") } }));
            return reply (405, "Method Not Allowed", "text/plain", "stateless", "Allow: POST\r\n");
        }
        if (method != "POST") return reply (405, "Method Not Allowed", "text/plain", "", "Allow: POST\r\n");

        auto msg = JSON::parse (body);
        auto rpc = msg["method"].toString();
        bool isRequest = msg.hasProperty ("id") && rpc.isNotEmpty();
        log.write ("mcp_http", obj ({ { "method", "POST" }, { "rpc", rpc }, { "isRequest", isRequest },
                                      { "session", header ("Mcp-Session-Id") }, { "protocolHeader", header ("MCP-Protocol-Version") },
                                      { "ua", header ("User-Agent") } }));
        if (! isRequest) return reply (202, "Accepted", {}, {});

        DynamicObject::Ptr resp = new DynamicObject();
        resp->setProperty ("jsonrpc", "2.0");
        resp->setProperty ("id", msg["id"]);
        String extra;
        if (rpc == "initialize")
        {
            auto requested = msg["params"]["protocolVersion"].toString();
            StringArray supported { "2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26" };
            auto pv = supported.contains (requested) ? requested : supported[0];
            String session;
            if (pv != "2026-07-28") { session = Uuid().toDashedString(); extra << "Mcp-Session-Id: " << session << "\r\n"; } // older clients expect one; we never require it back
            resp->setProperty ("result", var (obj ({ { "protocolVersion", pv },
                                                     { "capabilities", var (obj ({ { "tools", var (obj ({ { "listChanged", false } }).get()) } }).get()) },
                                                     { "serverInfo", var (obj ({ { "name", "sp-probe-master" }, { "version", "0.0.1" } }).get()) },
                                                     { "instructions", "Sonic Portal probe master. Call get_mix_telemetry." } }).get()));
            log.write ("mcp_initialize", obj ({ { "requested", requested }, { "negotiated", pv }, { "client", msg["params"]["clientInfo"] }, { "session", session } }));
        }
        else if (rpc == "ping")
            resp->setProperty ("result", var (new DynamicObject()));
        else if (rpc == "tools/list")
        {
            auto schema = obj ({ { "type", "object" }, { "properties", var (new DynamicObject()) } });
            auto tool = obj ({ { "name", "get_mix_telemetry" },
                               { "description", "Stub: returns the track plugins registered with this master (per IPC variant) and the master's playhead." },
                               { "inputSchema", var (schema.get()) } });
            Array<var> tools; tools.add (var (tool.get()));
            resp->setProperty ("result", var (obj ({ { "tools", tools } }).get()));
        }
        else if (rpc == "tools/call")
        {
            auto name = msg["params"]["name"].toString();
            if (name == "get_mix_telemetry")
            {
                auto text = JSON::toString (telemetry(), true);
                DynamicObject::Ptr c = new DynamicObject();
                c->setProperty ("type", "text"); c->setProperty ("text", text);
                Array<var> content; content.add (var (c.get()));
                resp->setProperty ("result", var (obj ({ { "content", content }, { "isError", false } }).get()));
                log.write ("mcp_tool_call", obj ({ { "tool", name }, { "tracks", countAll() } }));
            }
            else
                resp->setProperty ("error", var (obj ({ { "code", -32602 }, { "message", "unknown tool " + name } }).get()));
        }
        else
            resp->setProperty ("error", var (obj ({ { "code", -32601 }, { "message", "method not found: " + rpc } }).get()));

        reply (200, "OK", "application/json", JSON::toString (var (resp.get()), true), extra);
    }

    int countAll() { std::lock_guard<std::mutex> l (tracksLock); return (int) tracks.size(); }

    var telemetry()
    {
        Array<var> arr;
        {
            std::lock_guard<std::mutex> l (tracksLock);
            for (auto& [k, r] : tracks)
            {
                auto o = obj ({ { "track_id", r.id }, { "name", r.name }, { "variant", r.variant }, { "pid", r.pid },
                                { "proc", r.proc }, { "pongs", r.pongs }, { "rttMs", r.lastRttMs },
                                { "ageMs", nowMs() - r.lastSeen }, { "playhead", r.state } });
                arr.add (var (o.get()));
            }
        }
        PlayheadSnap s;
        { std::lock_guard<std::mutex> l (snapLock); s = snap; }
        return var (obj ({ { "master", instanceId }, { "masterPlayhead", snapVar (s) }, { "tracks", arr } }).get());
    }

    //==========================================================================
    static constexpr bool isMaster = SP_IS_MASTER != 0;
    int instanceNo = 0;
    String instanceId;
    JLog log;
    std::set<String> variants;
    std::atomic<bool> running { false };
    std::thread ipcThread, mcpThread;
    std::atomic<int> mcpPort { 0 };

    std::mutex snapLock;
    PlayheadSnap snap;
    std::atomic<uint64_t> blocks { 0 };
    std::atomic<int> minBlockSeen { INT_MAX }, maxBlockSeen { 0 };

    std::mutex nameLock;
    String trackName;
    int64 trackColour = -1;
    std::atomic<bool> nameDirty { false }, nameDirtyForSockets { false };

    std::mutex tracksLock;
    std::map<String, TrackRecord> tracks;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProbeProcessor)
};

void spProbeChannelContextHook (juce::AudioProcessor* p, Steinberg::Vst::IAttributeList* l)
{
    if (auto* probe = dynamic_cast<ProbeProcessor*> (p)) probe->channelContext (l);
}

// Called from the patched clap-juce-extensions wrapper with the raw clap_track_info flags.
void spProbeClapTrackFlags (juce::AudioProcessor* p, unsigned long long flags, const char* name)
{
    if (auto* probe = dynamic_cast<ProbeProcessor*> (p)) probe->clapTrackInfo (flags, name);
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ProbeProcessor(); }
