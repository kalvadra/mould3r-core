// JobServer.cpp — see JobServer.h.
#include "Http.h"   // first: it sets up the Windows headers

#include "Discovery.h"
#include "JobServer.h"
#include "Sha256.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <system_error>
#include <thread>

namespace fs = std::filesystem;
using namespace M3Net;

namespace
{
    std::string NewId()   // 128 random bits: can't be guessed
    {
        std::random_device rd;
        std::string s;
        for (int i = 0; i < 4; ++i)
        {
            char b[9];
            std::snprintf(b, sizeof(b), "%08x", (unsigned)rd());
            s += b;
        }
        return s;
    }

    std::string Size(uint64_t bytes)
    {
        if (bytes < 1000) return std::to_string(bytes) + " bytes";
        char b[32];
        if (bytes < 1000000) std::snprintf(b, sizeof(b), "%.0f KB", (double)bytes / 1e3);
        else std::snprintf(b, sizeof(b), "%.1f MB", (double)bytes / 1e6);
        return b;
    }

    bool SetSocketOptions(socket_t s)
    {
        // Never share the port: on Windows the usual SO_REUSEADDR would let another
        // program take it over.
        int yes = 1;
#ifdef _WIN32
        return ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&yes, sizeof(yes)) == 0;
#else
        return ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) == 0;
#endif
    }
}

struct JobServer::Impl
{
    struct Entry
    {
        JobStatus     status;
        JobRequest    request;
        SimJob::Files files;
        std::string   owner, from;       // fingerprint and name of who sent it
        bool          uploading = false;
        bool          cancel = false;
        bool          gone = false;      // nobody can ask for it any more; kept only for the window's list
        Clock::time_point created{}, started{}, ended{};
        std::chrono::steady_clock::time_point touched = std::chrono::steady_clock::now();
        uint64_t      order = 0;
    };
    using EntryPtr = std::shared_ptr<Entry>;
    static constexpr size_t kListed = 50;   // collected jobs the window still shows

    SimJob::Runner& runner;
    Options opt;
    std::function<void(const std::string&)> log;

    mutable std::mutex mu;             // everything below
    std::condition_variable wake;
    std::map<std::string, EntryPtr> jobs;
    uint64_t nextOrder = 0;
    bool running = false, stopping = false;
    int port = 0;

    std::string code;                  // open for pairing; empty: none
    int         wrongCodes = 0;
    std::chrono::steady_clock::time_point codeUntil{};

    std::mutex startStop;              // one Start / Stop at a time
    std::unique_ptr<httplib::Server> http;
    std::unique_ptr<Announcer> announcer;
    std::thread listener, queue;

    Impl(SimJob::Runner& r, Options o) : runner(r), opt(std::move(o))
    {
        opt.name = CleanName(opt.name);
        if (opt.name.empty()) opt.name = "Mould3r server";
    }

    void Log(const std::string& s) const { if (log) log(s); }
    static std::string Short(const std::string& id) { return id.substr(0, 6); }

    static void Reply(httplib::Response& res, int code, const std::string& body)
    {
        res.status = code;
        res.set_content(body, "application/json");
    }
    static void Refuse(httplib::Response& res, int code, const std::string& why) { Reply(res, code, ErrorJson(why)); }

    // `owner`: who is asking; empty for our own window. Someone else's job is
    // not there, as far as they can tell. (mu held)
    EntryPtr Find(const std::string& id, const std::string& owner) const
    {
        const auto it = jobs.find(id);
        return it == jobs.end() || it->second->gone || (!owner.empty() && owner != it->second->owner) ? nullptr : it->second;
    }

    // Jobs that will run before `e` (mu held).
    int Ahead(const Entry& e) const
    {
        int n = 0;
        for (const auto& [id, j] : jobs)
            if (j->status.stage == Stage::Running || (j->status.stage == Stage::Queued && j->order < e.order)) ++n;
        return n;
    }
    JobStatus StatusOf(const Entry& e) const     // mu held
    {
        JobStatus s = e.status;
        if (s.stage == Stage::Queued) s.ahead = Ahead(e);
        return s;
    }

    void End(Entry& e, Stage stage, std::string detail)   // mu held
    {
        if (detail.size() > 2000) detail.resize(2000);
        e.status.stage = stage;
        e.status.detail = std::move(detail);
        e.ended = Clock::now();
        e.touched = std::chrono::steady_clock::now();
        e.files.RemoveInput();
        if (stage != Stage::Finished || e.gone) e.files.RemoveOutput();
    }

    bool Paired(const std::string& who) const { return who == opt.identity->Fingerprint() || opt.peers->Find(who); }
    std::string NameOf(const std::string& who) const
    {
        const auto p = opt.peers->Find(who);
        return p ? p->name : "This window";
    }

    // ---- Requests ----------------------------------------------------------
    httplib::Server::HandlerResponse Gate(const httplib::Request& req, httplib::Response& res)
    {
        const auto handled = httplib::Server::HandlerResponse::Handled;
        if (req.has_header("Origin") || req.has_header("Sec-Fetch-Site"))   // browsers send these
            return Refuse(res, 403, "Web pages can't use this server."), handled;
        const bool info = req.path == "/info";   // answers any version, so that they can tell
        if (!info && req.get_header_value(kProtocolHeader) != std::to_string(kProtocol))
            return Refuse(res, 400, std::string("The request needs the header ") + kProtocolHeader + ": " + std::to_string(kProtocol) + "."), handled;
        const std::string who = PeerFingerprint(req.ssl);
        if (who.empty()) return Refuse(res, 403, "This connection doesn't say who it is."), handled;
        if (!info && req.path != "/pair" && !Paired(who))
        {
            res.set_header("Connection", "close");
            return Refuse(res, 401, "This Mould3r isn't paired with the server."), handled;
        }
        // Only POST and PUT carry anything.
        const bool body = req.has_header("Transfer-Encoding") || req.get_header_value_u64("Content-Length") > 0;
        if (body && req.method != "POST" && req.method != "PUT")
            return Refuse(res, 400, "This request can't have a body."), handled;
        return httplib::Server::HandlerResponse::Unhandled;
    }

    bool CodeOpen() const { return !code.empty() && std::chrono::steady_clock::now() < codeUntil; }   // mu held

    static bool ReadMessage(const httplib::ContentReader& read, std::string& text)
    {
        return read([&](const char* d, size_t n)
        {
            if (text.size() + n > kMaxMessageBytes) return false;
            text.append(d, n);
            return true;
        });
    }

    void Pair(const httplib::Request& req, httplib::Response& res, const httplib::ContentReader& read)
    {
        std::string text, error;
        if (!ReadMessage(read, text)) return Refuse(res, 413, "The message is too long.");
        PairMessage m;
        if (!FromJson(text, m, error)) return Refuse(res, 400, error);
        const std::string who = PeerFingerprint(req.ssl), &me = opt.identity->Fingerprint();
        PairMessage answer;
        answer.name = opt.name;
        std::string line;
        {
            std::lock_guard<std::mutex> lock(mu);
            if (!CodeOpen()) return Refuse(res, 403, "No code is open. Press \"Pair an app\" in the server's window to get one.");
            if (!Pairing::Same(m.proof, Pairing::Proof(code, Pairing::Side::App, me, who, m.name)))
            {
                const bool last = ++wrongCodes >= Pairing::kMaxAttempts;
                if (last) code.clear();
                line = std::string("Pairing: a wrong code was tried") + (last ? ". That was the last attempt, so the code is no longer valid" : "");
            }
            else
            {
                answer.proof = Pairing::Proof(code, Pairing::Side::Server, me, who, answer.name);
                code.clear();   // good for one
            }
        }
        if (!line.empty())
        {
            Log(line);
            return Refuse(res, 403, "That isn't the code the server is showing. Check it, or get a new one there.");
        }
        Peer p;
        p.fingerprint = who;
        p.name = m.name;
        p.pairedAt = (int64_t)Clock::to_time_t(Clock::now());
        if (answer.proof.empty() || !opt.peers->Put(p, error))
        {
            Log("Pairing with " + m.name + " failed: " + error);
            return Refuse(res, 500, "The server couldn't save the pairing.");
        }
        Log("Paired with " + m.name + " (" + Short(who) + ")");
        Reply(res, 200, ToJson(answer));
    }

    void Create(const httplib::Request& req, httplib::Response& res, const httplib::ContentReader& read)
    {
        std::string text, error;
        if (!ReadMessage(read, text)) return Refuse(res, 413, "The message is too long.");
        JobRequest r;
        if (!FromJson(text, r, error)) return Refuse(res, 400, error);
        if (std::find(opt.types.begin(), opt.types.end(), r.type) == opt.types.end())
            return Refuse(res, 400, std::string("This server doesn't run ") + SimJob::Info(r.type).label + " jobs.");
        if (r.inputBytes > opt.maxInputBytes)
            return Refuse(res, 413, "The job is " + Size(r.inputBytes) + "; this server takes up to " + Size(opt.maxInputBytes) + ".");
        std::error_code ec;
        const auto space = fs::space(opt.folder, ec);
        if (!ec && space.available < r.inputBytes + ((uint64_t)1 << 30))
            return Refuse(res, 507, "The server's disk is almost full.");

        const std::string who = PeerFingerprint(req.ssl), from = NameOf(who);
        JobStatus s;
        {
            std::lock_guard<std::mutex> lock(mu);
            if (stopping) return Refuse(res, 503, "The server is stopping.");
            if (!Paired(who)) return Refuse(res, 401, "This Mould3r isn't paired with the server.");   // removed just now: see Unpair
            size_t waiting = 0;
            for (const auto& [id, j] : jobs) waiting += j->status.stage == Stage::AwaitingInput || j->status.stage == Stage::Queued;
            if (waiting >= opt.maxWaiting) return Refuse(res, 503, "The server's queue is full.");
            const std::string id = NewId();
            auto e = std::make_shared<Entry>(Entry{ {}, r, SimJob::Files(opt.folder, "job-" + id), who, from });
            e->status.id = id;
            e->status.type = r.type;
            e->created = Clock::now();
            e->order = nextOrder++;
            jobs[id] = e;
            s = e->status;
        }
        Log("Job " + Short(s.id) + " accepted from " + from + ": " + SimJob::Info(r.type).label + ", " + Size(r.inputBytes));
        Reply(res, 201, ToJson(s));
    }

    void Upload(const httplib::Request& req, httplib::Response& res, const httplib::ContentReader& read)
    {
        EntryPtr e;
        {
            std::lock_guard<std::mutex> lock(mu);
            e = Find(req.matches[1], PeerFingerprint(req.ssl));
            if (!e) return Refuse(res, 404, "No such job.");
            if (e->status.stage != Stage::AwaitingInput || e->uploading) return Refuse(res, 409, "This job already has its input.");
            e->uploading = true;
        }
        const fs::path part = fs::path(e->files.in) += ".part";
        Sha256 hash;
        uint64_t got = 0;
        bool disk = true, tooMuch = false, whole = false;
        {
            std::ofstream f(part, std::ios::binary | std::ios::trunc);
            whole = read([&](const char* d, size_t n)
            {
                if (got + n > e->request.inputBytes) { tooMuch = true; return false; }
                f.write(d, (std::streamsize)n);
                if (!f) { disk = false; return false; }
                hash.Add(d, n);
                got += n;
                std::lock_guard<std::mutex> lock(mu);
                return !stopping && !e->cancel;
            });
            f.close();
            if (!f) disk = false;
        }
        const bool matches = whole && got == e->request.inputBytes && hash.Hex() == e->request.inputSha256;

        std::unique_lock<std::mutex> lock(mu);
        e->uploading = false;
        if (Ended(e->status.stage) || e->cancel || stopping)
        {
            if (!Ended(e->status.stage)) End(*e, Stage::Cancelled, stopping ? "The server was stopped." : "");
            e->files.RemoveInput();
            return Refuse(res, 409, "The job was cancelled.");
        }
        std::error_code ec;
        if (matches && disk) fs::rename(part, e->files.in, ec);
        if (!matches || !disk || ec)
        {
            const std::string why = !disk || ec ? "The server couldn't store the job (disk full?)."
                                  : tooMuch     ? "The input is larger than announced."
                                                : "The input didn't arrive as it was sent.";
            End(*e, Stage::Failed, why);
            lock.unlock();
            Log("Job " + Short(e->status.id) + " refused: " + why);
            return Refuse(res, !disk || ec ? 507 : 422, why);
        }
        e->status.stage = Stage::Queued;
        const JobStatus s = StatusOf(*e);
        lock.unlock();
        wake.notify_all();
        Reply(res, 200, ToJson(s));
    }

    void Get(const httplib::Request& req, httplib::Response& res)
    {
        std::lock_guard<std::mutex> lock(mu);
        const EntryPtr e = Find(req.matches[1], PeerFingerprint(req.ssl));
        if (!e) return Refuse(res, 404, "No such job.");
        e->touched = std::chrono::steady_clock::now();
        Reply(res, 200, ToJson(StatusOf(*e)));
    }

    void Result(const httplib::Request& req, httplib::Response& res)
    {
        EntryPtr e;
        {
            std::lock_guard<std::mutex> lock(mu);
            e = Find(req.matches[1], PeerFingerprint(req.ssl));
            if (!e) return Refuse(res, 404, "No such job.");
            if (e->status.stage != Stage::Finished) return Refuse(res, 409, "This job has no result.");
            e->touched = std::chrono::steady_clock::now();
        }
        auto f = std::make_shared<std::ifstream>(e->files.out, std::ios::binary);
        if (!*f) return Refuse(res, 500, "The result couldn't be read.");
        res.set_content_provider((size_t)e->status.resultBytes, "application/octet-stream",
            [this, f, e](size_t offset, size_t length, httplib::DataSink& sink)
            {
                { std::lock_guard<std::mutex> lock(mu); if (stopping) return false; }
                std::vector<char> buf(std::min<size_t>(length, 1 << 18));
                f->seekg((std::streamoff)offset);
                f->read(buf.data(), (std::streamsize)buf.size());
                return (size_t)f->gcount() == buf.size() && sink.write(buf.data(), buf.size());
            });
    }

    bool CancelJob(const std::string& id, bool forget, const std::string& by, const std::string& owner)   // false: no such job
    {
        std::string line;
        {
            std::lock_guard<std::mutex> lock(mu);
            const EntryPtr e = Find(id, owner);
            if (!e) return false;
            if (!Ended(e->status.stage))
            {
                line = "Job " + Short(id) + " cancelled by " + by;
                e->cancel = true;
                // A running one is ended by the queue, one being sent by its upload.
                if (e->status.stage != Stage::Running && !e->uploading) End(*e, Stage::Cancelled, "");
            }
            if (forget)
            {
                e->gone = true;
                if (Ended(e->status.stage)) e->files.RemoveAll();   // (else when it has ended)
            }
        }
        if (!line.empty()) Log(line);
        wake.notify_all();
        return true;
    }

    // ---- The queue: one job at a time ------------------------------------------
    void RunQueue()
    {
        using Steady = std::chrono::steady_clock;
        std::unique_lock<std::mutex> lock(mu);
        while (!stopping)
        {
            // Housekeeping: inputs that never came, ended jobs nobody collected,
            // and a list that would otherwise grow for ever.
            const auto now = Steady::now();
            auto idle = [&](const Entry& e) { return std::chrono::duration<double>(now - e.touched).count(); };
            size_t listed = 0;
            EntryPtr oldest;
            for (const auto& [id, j] : jobs)
            {
                Entry& e = *j;
                if (e.status.stage == Stage::AwaitingInput && !e.uploading && idle(e) > opt.inputWaitSeconds)
                    End(e, Stage::Failed, "The input never arrived.");
                if (Ended(e.status.stage) && !e.gone && idle(e) > opt.keepSeconds) { e.files.RemoveAll(); e.gone = true; }
                if (e.gone && Ended(e.status.stage)) { ++listed; if (!oldest || e.order < oldest->order) oldest = j; }
            }
            if (listed > kListed) { jobs.erase(std::string(oldest->status.id)); continue; }
            EntryPtr next;
            for (const auto& [id, j] : jobs)
                if (j->status.stage == Stage::Queued && (!next || j->order < next->order)) next = j;
            if (!next) { wake.wait_for(lock, std::chrono::seconds(1)); continue; }

            Entry& e = *next;
            e.status.stage = Stage::Running;
            e.started = Clock::now();
            lock.unlock();
            const std::string tag = "Job " + Short(e.status.id) + " ";
            const std::string line = RunOne(e, tag);
            Log(tag + line);
            lock.lock();
        }
        for (const auto& [id, j] : jobs)
            if (!Ended(j->status.stage) && !j->uploading) End(*j, Stage::Cancelled, "The server was stopped.");
    }

    std::string RunOne(Entry& e, const std::string& tag)   // returns the line for the log
    {
        const auto t0 = std::chrono::steady_clock::now();
        auto seconds = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
        Log(tag + "started");
        std::string error;
        std::unique_ptr<SimJob::Job> job = runner.Start(e.request.type, e.files, error);
        SimJob::Status st;
        bool late = false;
        if (!job) { st.state = SimJob::State::Failed; st.detail = error; }
        while (job)
        {
            st = job->Poll();
            bool cancel = false;
            {
                std::lock_guard<std::mutex> lock(mu);
                e.status.fraction = st.fraction;
                e.status.simTimeS = st.simTimeS;
                cancel = e.cancel || stopping;
            }
            if (SimJob::Ended(st.state)) break;
            late = late || seconds() > opt.maxJobSeconds;
            if (cancel || late) job->Cancel();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        job.reset();

        std::string hash;
        uint64_t bytes = 0;
        if (st.state == SimJob::State::Finished)
        {
            std::error_code ec;
            bytes = (uint64_t)fs::file_size(e.files.out, ec);
            hash = ec ? std::string() : Sha256::OfFile(e.files.out);
            if (hash.empty()) { st.state = SimJob::State::Failed; st.detail = "The result couldn't be read."; }
        }
        char took[32];
        std::snprintf(took, sizeof(took), "%.1f s", seconds());

        std::lock_guard<std::mutex> lock(mu);
        e.status.exitCode = st.exitCode;
        if (e.cancel || stopping || st.state == SimJob::State::Cancelled)
        {
            const bool timedOut = late && !e.cancel && !stopping;
            End(e, timedOut ? Stage::Failed : Stage::Cancelled,
                timedOut ? "The job reached the server's time limit." : stopping ? "The server was stopped." : "");
            return std::string(timedOut ? "stopped at the time limit" : "stopped") + " after " + took;
        }
        if (st.state == SimJob::State::Failed)
        {
            End(e, Stage::Failed, st.detail);
            return "failed after " + std::string(took) + ": " + st.detail;
        }
        e.status.fraction = 1.0;
        e.status.resultBytes = bytes;
        e.status.resultSha256 = hash;
        End(e, Stage::Finished, "");
        return "finished in " + std::string(took) + ", result " + Size(bytes);
    }

    // ---- Start / Stop --------------------------------------------------------------
    bool Start(std::string& error)
    {
        std::lock_guard<std::mutex> one(startStop);
        if (running) return true;
        if (!opt.identity || !opt.peers) { error = "The server has no network identity."; return false; }
        std::error_code ec;
        fs::create_directories(opt.folder, ec);
        if (!fs::is_directory(opt.folder, ec))
        {
            error = "Couldn't create the server's job folder.";
            return false;
        }

        auto svr = MakeServer(*opt.identity);
        if (!svr) { error = "Encryption couldn't be set up."; return false; }
        svr->set_socket_options([](socket_t s) { SetSocketOptions(s); });
        svr->set_payload_max_length((size_t)opt.maxInputBytes);
        svr->set_read_timeout(30);
        svr->set_write_timeout(30);
        svr->set_keep_alive_timeout(10);
        svr->set_keep_alive_max_count(1000000);   // a client asks a few times a second for hours
        svr->set_pre_routing_handler([this](const httplib::Request& q, httplib::Response& r) { return Gate(q, r); });
        svr->set_exception_handler([](const httplib::Request&, httplib::Response& r, std::exception_ptr)
                                   { Refuse(r, 500, "The server had a problem with this request."); });
        svr->set_error_handler([](const httplib::Request&, httplib::Response& r)
                               { if (r.body.empty()) r.set_content(ErrorJson("Not something this server does."), "application/json"); });
        const std::string job = "/jobs/([0-9a-f]{32})";
        svr->Get("/info", [this](const httplib::Request& q, httplib::Response& r)
        {
            ServerInfo i;
            i.protocol = kProtocol;
            i.name = opt.name;
            i.version = opt.version;
            for (SimJob::Type t : opt.types) i.jobs.push_back(SimJob::Info(t).name);
            i.paired = Paired(PeerFingerprint(q.ssl));
            Reply(r, 200, ToJson(i));
        });
        svr->Post("/pair", [this](const httplib::Request& q, httplib::Response& r, const httplib::ContentReader& c) { Pair(q, r, c); });
        svr->Post("/jobs", [this](const httplib::Request& q, httplib::Response& r, const httplib::ContentReader& c) { Create(q, r, c); });
        svr->Put(job + "/input", [this](const httplib::Request& q, httplib::Response& r, const httplib::ContentReader& c) { Upload(q, r, c); });
        svr->Get(job, [this](const httplib::Request& q, httplib::Response& r) { Get(q, r); });
        svr->Get(job + "/result", [this](const httplib::Request& q, httplib::Response& r) { Result(q, r); });
        svr->Delete(job, [this](const httplib::Request& q, httplib::Response& r)
        {
            if (!CancelJob(q.matches[1], true, "its sender", PeerFingerprint(q.ssl))) return Refuse(r, 404, "No such job.");
            r.status = 204;
        });

        const char* where = opt.network ? "0.0.0.0" : "127.0.0.1";
        const int got = opt.port == 0 ? svr->bind_to_any_port(where) : svr->bind_to_port(where, opt.port) ? opt.port : -1;
        if (got <= 0)
        {
            error = "Port " + std::to_string(opt.port) + " is already in use on this PC. Is the server already running?";
            return false;
        }
        // The port is ours, so no other server is using this folder: clear what a
        // crash or a power cut left in it.
        for (const auto& f : fs::directory_iterator(opt.folder, ec))
            if (f.path().filename().string().rfind("job-", 0) == 0) { std::error_code e2; fs::remove(f.path(), e2); }
        {
            std::lock_guard<std::mutex> lock(mu);
            jobs.clear();
            code.clear();
            stopping = false;
            running = true;
            port = got;
        }
        http = std::move(svr);
        listener = std::thread([this] { http->listen_after_bind(); });
        queue = std::thread([this] { RunQueue(); });
        http->wait_until_ready();
        Log("Server started on port " + std::to_string(got) + (opt.network ? ", for this PC and others on its networks" : ", for this PC only"));
        if (opt.network)
        {
            std::string why;
            announcer = Announcer::Start(opt.name, got, opt.identity->Fingerprint(), why);
            if (!announcer) Log("Apps can't find this server by themselves (" + why + "), but they can connect to its address");
        }
        return true;
    }

    void Stop()
    {
        std::lock_guard<std::mutex> one(startStop);
        {
            std::lock_guard<std::mutex> lock(mu);
            if (!running) return;
            stopping = true;
            code.clear();
        }
        wake.notify_all();
        announcer.reset();
        queue.join();        // ends the running job first
        http->stop();
        listener.join();     // and every request being answered
        http.reset();
        {
            std::lock_guard<std::mutex> lock(mu);
            for (const auto& [id, j] : jobs) j->files.RemoveAll();
            running = false;
            port = 0;
        }
        Log("Server stopped");
    }
};

JobServer::JobServer(SimJob::Runner& runner, Options options) : m(std::make_unique<Impl>(runner, std::move(options))) {}
JobServer::~JobServer() { Stop(); }
bool JobServer::Start(std::string& error) { return m->Start(error); }
void JobServer::Stop() { m->Stop(); }
bool JobServer::Running() const { std::lock_guard<std::mutex> lock(m->mu); return m->running && !m->stopping; }
int  JobServer::Port() const { std::lock_guard<std::mutex> lock(m->mu); return m->port; }
bool JobServer::Cancel(const std::string& id) { return m->CancelJob(id, false, "this window", ""); }
void JobServer::SetLog(std::function<void(const std::string&)> log) { m->log = std::move(log); }

std::vector<JobServer::JobView> JobServer::Jobs() const
{
    std::lock_guard<std::mutex> lock(m->mu);
    std::vector<std::pair<uint64_t, JobView>> v;
    for (const auto& [id, e] : m->jobs)
        v.push_back({ e->order, { m->StatusOf(*e), e->from, e->request.inputBytes, e->created, e->started, e->ended } });
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<JobView> out;
    for (auto& x : v) out.push_back(std::move(x.second));
    return out;
}

std::string JobServer::OpenPairing()
{
    std::lock_guard<std::mutex> lock(m->mu);
    if (!m->running || m->stopping) return {};
    m->code = Pairing::NewCode();
    m->wrongCodes = 0;
    m->codeUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds((int64_t)(m->opt.codeSeconds * 1000.0));
    return m->code;
}
void JobServer::ClosePairing() { std::lock_guard<std::mutex> lock(m->mu); m->code.clear(); }
double JobServer::PairingSecondsLeft() const
{
    std::lock_guard<std::mutex> lock(m->mu);
    return m->CodeOpen() ? std::chrono::duration<double>(m->codeUntil - std::chrono::steady_clock::now()).count() : 0.0;
}

bool JobServer::Unpair(const std::string& fingerprint, std::string& error)
{
    const std::string name = m->NameOf(fingerprint);
    const bool saved = m->opt.peers->Remove(fingerprint, error);
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(m->mu);
        for (const auto& [id, e] : m->jobs) if (e->owner == fingerprint && !e->gone) ids.push_back(id);
    }
    for (const std::string& id : ids) m->CancelJob(id, true, "removing " + name, "");
    m->Log("Removed " + name + " (" + Impl::Short(fingerprint) + "): it has to pair again to use this server");
    return saved;
}
