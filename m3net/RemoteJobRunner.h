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
// For now `host` is this PC (see JobServer). No wx.
// ===========================================================================

#include <string>

#include "Protocol.h"

class RemoteJobRunner : public SimJob::Runner
{
public:
    // `name`: what to call the server in messages.
    RemoteJobRunner(std::string name, std::string host, int port)
        : m_name(std::move(name)), m_host(std::move(host)), m_port(port) {}

    std::string Name() const override { return m_name; }
    std::unique_ptr<SimJob::Job> Start(SimJob::Type type, const SimJob::Files& files, std::string& error) override;

    // Ask a server who it is. Waits up to ~3 s; false with the reason if there
    // is none, or one that speaks another version.
    static bool Ask(const std::string& host, int port, M3Net::ServerInfo& info, std::string& error);

private:
    std::string m_name, m_host;
    int         m_port;
};
