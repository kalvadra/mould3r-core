#pragma once
// ===========================================================================
// RemoteJobRunner — runs SimJob jobs on a server (JobServer), as
// LocalJobRunner runs them here: same interface, same two files. It sends the
// input, follows the job, and fetches the output to where the caller asked,
// checking both against their SHA-256.
//
//  * Start returns at once; connecting, sending and fetching happen on the
//    job's own thread, and show as State::Pending with a line saying which.
//  * Cancel tells the server, but never waits for it: the job ends here within
//    two seconds whatever the server does.
//  * A server that stops answering for ~15 s while a job runs ends the job as
//    Failed; shorter gaps are ridden out.
//
// Every connection is encrypted, and must show the certificate the server was
// paired with before anything is sent on it.
//
// A dropped connection is tried again for two minutes before a job is given up.
// No wx.
// ===========================================================================

#include <string>

#include "Identity.h"
#include "Pairing.h"
#include "Protocol.h"

class RemoteJobRunner : public SimJob::Runner
{
public:
    // `name`: what to call the server in messages. `fingerprint`: whose
    // certificate it must show (from Pair, by way of a PeerList).
    RemoteJobRunner(std::shared_ptr<const Identity> me, std::string name, std::string host, int port, std::string fingerprint)
        : m_me(std::move(me)), m_name(std::move(name)), m_host(std::move(host)), m_port(port), m_fingerprint(std::move(fingerprint)) {}

    std::string Name() const override { return m_name; }
    std::unique_ptr<SimJob::Job> Start(SimJob::Type type, const SimJob::Files& files, std::string& error) override;

    // Ask a server who it is. Waits up to ~3 s. `fingerprint` is whose
    // certificate it showed: compare it with the one it was paired with before
    // believing anything in `info`.
    enum class Answer { Ok, Nobody, OtherVersion };   // not Ok: `error` says why
    static Answer Ask(const Identity& me, const std::string& host, int port, M3Net::ServerInfo& info, std::string& fingerprint, std::string& error);

    // Pair with the server there, using the code its window shows (as typed) and
    // `myName` for its list. `server` is then what to keep. Waits up to ~10 s.
    static bool Pair(const Identity& me, const std::string& host, int port, const std::string& code,
                     const std::string& myName, Peer& server, std::string& error);

private:
    std::shared_ptr<const Identity> m_me;
    std::string m_name, m_host;
    int         m_port;
    std::string m_fingerprint;
};
