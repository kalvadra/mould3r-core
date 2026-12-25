#pragma once
// ===========================================================================
// JobServer — takes simulation jobs over HTTP and runs them, one at a time,
// on a SimJob::Runner (the server's own LocalJobRunner). The messages are
// Protocol.h's; docs/protocol.md describes them.
//
// WHAT IT ACCEPTS: a job type from SimJob's fixed list, one input file and
// nothing else. There is no request that names a program, a command or a
// path. The checks, in order: who is asking, the message (strict), its size,
// room on the disk, then the file against its SHA-256. What is inside the file
// is checked by the worker process that solves it, which has a time limit
// here and a memory limit from the runner.
//
// WHO IT ANSWERS: programs it is paired with (Pairing.h), known by the
// certificate of their encrypted connection, checked on every request. Anyone
// else can ask only who the server is, and try to pair, which works only while
// a code is open. A job can be followed, fetched and cancelled only by the
// program that sent it. Our own identity counts as paired, for the window's
// test job.
//
// WHERE: on 127.0.0.1 alone, or (Options::network) on every network this PC is
// on, where apps then also find it by themselves (Discovery.h).
//
// All public functions are safe from any thread. No wx.
// ===========================================================================

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Identity.h"
#include "Pairing.h"
#include "Protocol.h"

class JobServer
{
public:
    using Clock = std::chrono::system_clock;

    struct Options
    {
        std::string           name = "Mould3r server";
        std::string           version = "0";
        int                   port = M3Net::kDefaultPort;   // 0: any free one
        bool                  network = false;              // accept other PCs too
        std::vector<SimJob::Type> types = { SimJob::Type::MeshTet, SimJob::Type::Fill3D };   // what it offers
        std::shared_ptr<const Identity> identity;           // ours (required)
        std::shared_ptr<PeerList>       peers;              // who is paired (required)
        double                codeSeconds = Pairing::kCodeSeconds;
        std::filesystem::path folder;                       // for job files; the server's own, cleared on Start
        uint64_t              maxInputBytes = (uint64_t)2 << 30;
        size_t                maxWaiting = 16;              // jobs not started yet
        double                maxJobSeconds = 24.0 * 3600;
        double                inputWaitSeconds = 120.0;     // for an accepted job's input to start arriving
        double                keepSeconds = 3600.0;         // an ended job (and its result) nobody collected
    };

    // A job, for the server's own window.
    struct JobView
    {
        M3Net::JobStatus  status;
        std::string       from;                             // who sent it
        uint64_t          inputBytes = 0;
        Clock::time_point created{}, started{}, ended{};    // epoch: not yet
    };

    JobServer(SimJob::Runner& runner, Options options);
    ~JobServer();   // stops
    JobServer(const JobServer&) = delete;
    JobServer& operator=(const JobServer&) = delete;

    bool Start(std::string& error);
    void Stop();             // cancels what is running; waits for it
    bool Running() const;
    int  Port() const;       // the real one, while running

    std::vector<JobView> Jobs() const;   // oldest first, with the last 50 that are over
    bool Cancel(const std::string& id);

    // ---- Pairing: one code at a time, good for one program, for five minutes
    // or five wrong attempts.
    std::string OpenPairing();           // the code to show; a new one each time. Empty: not running
    void        ClosePairing();
    double      PairingSecondsLeft() const;   // 0: no code is open
    // Forget a program: its jobs are cancelled, and its next request is refused.
    // False if the list couldn't be saved, so it would be back after a restart.
    bool        Unpair(const std::string& fingerprint, std::string& error);

    // One line per event, from the server's threads. Set before Start.
    void SetLog(std::function<void(const std::string&)> log);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};
