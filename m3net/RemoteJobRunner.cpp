// RemoteJobRunner.cpp — see RemoteJobRunner.h.
#include "Http.h"   // first: it sets up the Windows headers

#include "RemoteJobRunner.h"
#include "Sha256.h"

#include <chrono>
#include <cmath>
#include <fstream>
#include <mutex>
#include <system_error>
#include <thread>

namespace fs = std::filesystem;
using namespace M3Net;
using Steady = std::chrono::steady_clock;

namespace
{
    // How long a server may be out of reach (Wi-Fi, a cable, a VPN reconnecting)
    // before we give its job up. It goes on with the job meanwhile.
    constexpr double kLostSeconds = 120.0;

    double Since(Steady::time_point t) { return std::chrono::duration<double>(Steady::now() - t).count(); }

    // One job's thread and what it shares with the caller. The thread keeps it
    // alive, so the caller can let go of the job at any moment.
    struct Work : std::enable_shared_from_this<Work>
    {
        std::shared_ptr<const Identity> me;
        std::shared_ptr<std::string>    fingerprint;   // the server's
        std::string   name, host;
        int           port = 0;
        SimJob::Type  type = SimJob::Type::MeshTet;
        SimJob::Files files;

        std::mutex       mu;            // everything below
        SimJob::Status   status;
        bool             cancel = false, done = false;
        Steady::time_point cancelledAt{};
        httplib::SSLClient* busy = nullptr;   // the connection a Cancel may cut

        explicit Work(const SimJob::Files& f) : files(f) {}

        httplib::Headers Headers() const { return { { kProtocolHeader, std::to_string(kProtocol) } }; }
        bool Cancelled() { std::lock_guard<std::mutex> l(mu); return cancel; }
        void Say(const std::string& what)
        {
            std::lock_guard<std::mutex> l(mu);
            status.state = SimJob::State::Pending;
            status.detail = what;
        }
        void Fail(const std::string& why)
        {
            std::lock_guard<std::mutex> l(mu);
            status.state = SimJob::State::Failed;
            status.detail = why;
        }
        void RequestCancel()
        {
            std::lock_guard<std::mutex> l(mu);
            if (cancel || done) return;
            cancel = true;
            cancelledAt = Steady::now();
            if (busy) busy->stop();
        }

        std::string NoAnswer() const { return name + " isn't answering. Is it switched on, and the server started?"; }
        std::string Lost(const httplib::Result& r) const
        {
            return r.error() == httplib::Error::SSLServerVerification ? Why(r) : "Lost the connection to " + name + ".";
        }
        // What the server said was wrong, or that it said nothing.
        std::string Why(const httplib::Result& r) const
        {
            if (!r && r.error() == httplib::Error::SSLServerVerification)
                return "What answers as " + name + " isn't the server you paired with. If it was reset or reinstalled, pair again.";
            if (!r) return NoAnswer();
            const std::string e = ErrorFromJson(r->body);
            return name + ": " + (e.empty() ? "unexpected answer (HTTP " + std::to_string(r->status) + ")." : e);
        }

        void Run()
        {
            const auto conn = Connect(*me, host, port, fingerprint);
            httplib::SSLClient& c = *conn;
            c.set_connection_timeout(5);
            c.set_read_timeout(30);
            c.set_write_timeout(30);
            c.set_keep_alive(true);
            { std::lock_guard<std::mutex> l(mu); busy = &c; }
            std::string id;
            Follow(c, id);
            { std::lock_guard<std::mutex> l(mu); busy = nullptr; }
            // Whatever happened, the server needn't keep the job.
            if (!id.empty())
            {
                const auto bye = Connect(*me, host, port, fingerprint);
                bye->set_connection_timeout(2);
                bye->set_read_timeout(5);
                bye->Delete("/jobs/" + id, Headers());
            }
        }

        void Follow(httplib::SSLClient& c, std::string& id)
        {
            // ---- Announce the job --------------------------------------------------
            Say("Connecting to " + name + "...");
            JobRequest q;
            q.type = type;
            std::error_code ec;
            q.inputBytes = (uint64_t)fs::file_size(files.in, ec);
            q.inputSha256 = ec ? std::string() : Sha256::OfFile(files.in);
            if (q.inputSha256.empty()) return Fail("The job file couldn't be read.");
            if (Cancelled()) return;
            std::string error;
            JobStatus s;
            httplib::Result r = c.Post("/jobs", Headers(), ToJson(q), "application/json");
            if (!r || r->status != 201) return Fail(Why(r));
            if (!FromJson(r->body, s, error)) return Fail(name + ": " + error);
            id = s.id;
            const std::string path = "/jobs/" + id;

            // ---- Send the input ----------------------------------------------------
            {
                std::ifstream f(files.in, std::ios::binary);
                std::vector<char> buf(1 << 18);
                int shown = -1;
                r = c.Put(path + "/input", Headers(), (size_t)q.inputBytes,
                    [&](size_t offset, size_t length, httplib::DataSink& sink)
                    {
                        if (Cancelled()) return false;
                        const int pct = (int)(100.0 * (double)offset / (double)q.inputBytes);
                        if (pct != shown) Say("Sending the job to " + name + "... " + std::to_string(shown = pct) + "%");
                        const size_t n = std::min(length, buf.size());
                        f.seekg((std::streamoff)offset);
                        f.read(buf.data(), (std::streamsize)n);
                        return (size_t)f.gcount() == n && sink.write(buf.data(), n);
                    }, "application/octet-stream");
            }
            if (Cancelled()) return;
            if (!r || r->status != 200) return Fail(Why(r));

            // ---- Follow it ---------------------------------------------------------
            auto heard = Steady::now();
            for (;;)
            {
                if (Cancelled()) return;
                r = c.Get(path, Headers());
                if (!r)
                {
                    if (Cancelled()) return;
                    // Someone else there now: nothing to wait for.
                    if (Since(heard) > kLostSeconds || r.error() == httplib::Error::SSLServerVerification) return Fail(Lost(r));
                    if (Since(heard) > 3.0) Say("Lost the connection to " + name + ", trying again...");
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }
                if (r->status == 404) return id.clear(), Fail(name + " no longer has this job. Was the server restarted?");
                if (r->status != 200) return Fail(Why(r));
                if (!FromJson(r->body, s, error)) return Fail(name + ": " + error);
                heard = Steady::now();
                if (s.stage == Stage::Queued)
                    Say("Waiting for " + name + (s.ahead > 0 ? " (" + std::to_string(s.ahead) + (s.ahead == 1 ? " job ahead)" : " jobs ahead)") : std::string()) + "...");
                else if (s.stage == Stage::Running)
                {
                    std::lock_guard<std::mutex> l(mu);
                    status.state = SimJob::State::Running;
                    status.fraction = s.fraction;
                    status.simTimeS = s.simTimeS;
                    status.detail.clear();
                }
                else if (Ended(s.stage)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            { std::lock_guard<std::mutex> l(mu); status.exitCode = s.exitCode; status.fraction = s.fraction; status.simTimeS = s.simTimeS; }
            if (s.stage != Stage::Finished)
                return Fail(name + ": " + (!s.detail.empty() ? s.detail : std::string("The job was cancelled on the server.")));

            // ---- Fetch the output ----------------------------------------------------
            const fs::path part = fs::path(files.out) += ".part";
            Sha256 hash;
            uint64_t got = 0;
            bool disk = true;
            heard = Steady::now();
            for (;;)   // from the start again if the connection drops
            {
                got = 0;
                hash = Sha256();
                std::ofstream f(part, std::ios::binary | std::ios::trunc);
                int shown = -1;
                r = c.Get(path + "/result", Headers(),
                    [&](const httplib::Response& head) { return head.status == 200; },
                    [&](const char* d, size_t n)
                    {
                        heard = Steady::now();
                        got += n;
                        if (got > s.resultBytes || Cancelled()) return false;
                        hash.Add(d, n);
                        f.write(d, (std::streamsize)n);
                        const int pct = (int)(100.0 * (double)got / (double)s.resultBytes);
                        if (pct != shown) Say("Fetching the result from " + name + "... " + std::to_string(shown = pct) + "%");
                        return disk = (bool)f;
                    });
                f.close();
                disk = disk && (bool)f;
                if (r || !disk || Cancelled() || got > s.resultBytes) break;
                if (Since(heard) > kLostSeconds || r.error() == httplib::Error::SSLServerVerification) return Fail(Lost(r));
                Say("Lost the connection to " + name + ", trying again...");
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            if (Cancelled()) return;
            if (!disk) return Fail("The result couldn't be stored (disk full?).");
            if (!r || r->status != 200 || got != s.resultBytes || hash.Hex() != s.resultSha256)
                return Fail("The result didn't arrive whole from " + name + ".");
            fs::rename(part, files.out, ec);
            if (ec) return Fail("The result couldn't be stored: " + ec.message());
            std::lock_guard<std::mutex> l(mu);
            status.state = SimJob::State::Finished;
            status.detail.clear();
        }
    };

    class RemoteJob : public SimJob::Job
    {
    public:
        explicit RemoteJob(std::shared_ptr<Work> w) : m_w(std::move(w)) {}
        ~RemoteJob() override { m_w->RequestCancel(); }

        SimJob::Status Poll() override
        {
            std::lock_guard<std::mutex> l(m_w->mu);
            if (SimJob::Ended(m_last.state)) return m_last;
            m_last = m_w->status;
            if (m_w->cancel)
            {
                // Once its thread is done with the files; or after 2 s, regardless.
                const bool gone = m_w->done || Since(m_w->cancelledAt) > 2.0;
                m_last.state = gone ? SimJob::State::Cancelled : SimJob::State::Pending;
                m_last.detail.clear();
            }
            else if (SimJob::Ended(m_last.state) && !m_w->done)
                m_last.state = SimJob::State::Pending;   // still letting go of the files
            return m_last;
        }
        void Cancel() override { m_w->RequestCancel(); }

    private:
        std::shared_ptr<Work> m_w;
        SimJob::Status m_last;
    };
}

std::unique_ptr<SimJob::Job> RemoteJobRunner::Start(SimJob::Type type, const SimJob::Files& files, std::string& error)
{
    // (An empty fingerprint would mean "whoever answers".)
    if (!m_me || !IsHash(m_fingerprint)) { error = "Mould3r isn't paired with " + m_name + "."; return nullptr; }
    auto w = std::make_shared<Work>(files);
    w->me = m_me;
    w->fingerprint = std::make_shared<std::string>(m_fingerprint);
    w->name = m_name;
    w->host = m_host;
    w->port = m_port;
    w->type = type;
    w->status.detail = "Connecting to " + m_name + "...";
    try
    {
        std::thread([w]
        {
            try { w->Run(); }
            catch (const std::exception& e) { w->Fail(std::string("The job couldn't be sent: ") + e.what()); }
            std::lock_guard<std::mutex> l(w->mu);
            w->busy = nullptr;
            w->done = true;
        }).detach();
    }
    catch (const std::system_error&)
    {
        error = "Couldn't start the job: too many threads.";
        return nullptr;
    }
    return std::make_unique<RemoteJob>(std::move(w));
}

RemoteJobRunner::Answer RemoteJobRunner::Ask(const Identity& me, const std::string& host, int port, ServerInfo& info,
                                             std::string& fingerprint, std::string& error)
{
    info = ServerInfo{};
    const auto seen = std::make_shared<std::string>();
    const auto c = Connect(me, host, port, seen);
    c->set_connection_timeout(2);
    c->set_read_timeout(3);
    const httplib::Result r = c->Get("/info");
    fingerprint = *seen;
    if (!r)
    {
        // Something is there, but it doesn't speak this: the first version of the
        // server had no encryption.
        const bool there = r.error() == httplib::Error::SSLConnection || r.error() == httplib::Error::Read;
        error = there ? "Something answers there, but not as this Mould3r expects. If it is the server, update it." : "Nothing is answering there.";
        return there ? Answer::OtherVersion : Answer::Nobody;
    }
    if (r->status != 200 || !FromJson(r->body, info, error))
    {
        error = "That isn't a Mould3r server.";
        return Answer::OtherVersion;
    }
    if (info.protocol == kProtocol) return Answer::Ok;
    error = info.protocol > kProtocol ? "The server is newer than this Mould3r: update Mould3r."
                                      : "The server is older than this Mould3r: update the server.";
    return Answer::OtherVersion;
}

bool RemoteJobRunner::Pair(const Identity& me, const std::string& host, int port, const std::string& typed,
                           const std::string& myName, Peer& server, std::string& error)
{
    std::string code;
    if (!Pairing::ReadCode(typed, code)) { error = "A code has 16 letters and digits, like 7K3M-Q9TD-X2VB-84HN."; return false; }

    // Whose certificate this connection shows is what both proofs are about. From
    // here on it can't change.
    const auto seen = std::make_shared<std::string>();
    const auto c = Connect(me, host, port, seen);
    c->set_connection_timeout(3);
    c->set_read_timeout(5);
    c->set_keep_alive(true);
    const char* silent = "The server isn't answering. Is it started?";
    const httplib::Headers h = { { kProtocolHeader, std::to_string(kProtocol) } };
    if (!c->Get("/info", h) || !IsHash(*seen)) { error = silent; return false; }

    PairMessage mine, theirs;
    mine.name = CleanName(myName);
    if (mine.name.empty()) mine.name = "Mould3r";
    mine.proof = Pairing::Proof(code, Pairing::Side::App, *seen, me.Fingerprint(), mine.name);
    const httplib::Result r = c->Post("/pair", h, ToJson(mine), "application/json");
    if (!r) { error = silent; return false; }
    if (r->status != 200)
    {
        error = ErrorFromJson(r->body);
        if (error.empty()) error = "The server gave an unexpected answer (HTTP " + std::to_string(r->status) + ").";
        return false;
    }
    if (!FromJson(r->body, theirs, error)) return false;
    if (!Pairing::Same(theirs.proof, Pairing::Proof(code, Pairing::Side::Server, *seen, me.Fingerprint(), theirs.name)))
    {
        error = "What answered couldn't prove that it knows the code, so it isn't the server showing it. Nothing was paired.";
        return false;
    }
    server.fingerprint = *seen;
    server.name = theirs.name;
    server.address = host + ":" + std::to_string(port);
    server.pairedAt = (int64_t)std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    return true;
}
