// net_test.cpp — JobServer and RemoteJobRunner together, over the real network
// stack on this PC, with this program as the worker (as Mould3r and the server
// launch themselves).
//
// No wx / GL / OCC. Usage: net_test <scratch folder>
#include "Http.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#include "Fill3DJob.h"
#include "Discovery.h"
#include "JobServer.h"
#include "LocalJobRunner.h"
#include "MeshWorker.h"
#include "RemoteJobRunner.h"
#include "SampleJob.h"
#include "Sha256.h"



namespace fs = std::filesystem;
using namespace M3Net;
using SimJob::State;
using Steady = std::chrono::steady_clock;

namespace
{
    int g_failed = 0;
    void Check(bool ok, const std::string& what)
    {
        std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
        std::fflush(stdout);
        if (!ok) ++g_failed;
    }
    double Since(Steady::time_point t) { return std::chrono::duration<double>(Steady::now() - t).count(); }
    void Pause(int ms = 20) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
    std::string Load(const fs::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
    }
    std::string Bytes(Flow3D::FillResult r, const fs::path& scratch)   // without the run times
    {
        r.stats.solveSeconds = r.stats.totalSeconds = r.stats.thermalSeconds = 0.0;
        std::string e;
        Flow3D::WriteFillOutput(scratch, r, e);
        return Load(scratch);
    }
    template <class F> bool Until(F f, double seconds)
    {
        const auto t = Steady::now();
        while (!f()) { if (Since(t) > seconds) return false; Pause(); }
        return true;
    }
    SimJob::Status Finish(SimJob::Job& j)
    {
        SimJob::Status st;
        while (st = j.Poll(), !SimJob::Ended(st.state)) Pause();
        return st;
    }
    size_t FilesIn(const fs::path& d)
    {
        size_t n = 0;
        std::error_code ec;
        for (const auto& f : fs::directory_iterator(d, ec)) { (void)f; ++n; }
        return n;
    }
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    if (argc >= 4)
    {
        if (std::getenv("NET_TEST_CRASH")) std::abort();
        const std::string sw = fs::path(argv[1]).string();
        if (sw == kFillWorkerSwitch) return RunFillWorker(argv[2], argv[3]);
        if (sw == kMeshWorkerSwitch) return RunMeshWorker(argv[2], argv[3]);
        return 99;
    }
    const fs::path dir = argc > 1 ? fs::absolute(argv[1]) : fs::absolute("net-test");
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::path exe = fs::absolute(argv[0]);
    if (!fs::exists(exe)) exe += ".exe";
    std::string err;

    // ---- SHA-256: the published examples ------------------------------------
    {
        auto of = [](const std::string& s) { Sha256 h; h.Add(s.data(), s.size()); return h.Hex(); };
        Check(of("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 of nothing");
        Check(of("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 of abc");
        Sha256 h;
        const std::string a(997, 'a');
        size_t left = 1000000;
        while (left) { const size_t n = std::min(left, a.size()); h.Add(a.data(), n); left -= n; }
        Check(h.Hex() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", "sha256 of a million a, in odd pieces");
    }

    // ---- A server -------------------------------------------------------------
    std::string note;
    const fs::path keys = dir / fs::path(u8"keys J\u00f6rg");
    const auto serverId = Identity::Load(keys / "server.dat", note, err);
    const auto me = Identity::Load(keys / "app.dat", note, err);
    const auto stranger = Identity::Load(keys / "stranger.dat", note, err);
    Check(serverId && me && stranger && note.empty(), "identities made " + err);
    if (!serverId || !me || !stranger) return 1;
    Check(IsHash(me->Fingerprint()) && me->Fingerprint() != serverId->Fingerprint(), "each has its own fingerprint");
    {
        const auto again = Identity::Load(keys / "app.dat", note, err);
        Check(again && again->Fingerprint() == me->Fingerprint() && note.empty(), "and keeps it");
#ifdef _WIN32
        Check(Load(keys / "app.dat").find("PRIVATE KEY") == std::string::npos, "the key isn't readable in the file");
#else
        Check((fs::status(keys / "app.dat").permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write), "only the user may read the file");
#endif
        std::ofstream(keys / "bad.dat") << "nonsense";
        const auto fresh = Identity::Load(keys / "bad.dat", note, err);
        Check(fresh && !note.empty() && fs::exists(keys / "bad.dat.bad"), "a damaged one is replaced, and says so");
    }
    const auto peers = std::make_shared<PeerList>(dir / "paired.json");
    Check(peers->Load(err) && peers->All().empty(), "nobody paired yet");

    LocalJobRunner here(exe);
    JobServer::Options opt;
    opt.name = "Workshop PC";
    opt.version = "test";
    opt.port = 0;
    opt.identity = serverId;
    opt.peers = peers;
    opt.folder = dir / fs::path(u8"server J\u00f6rg");
    opt.maxWaiting = 3;
    std::mutex logMu;
    std::vector<std::string> log;
    auto server = std::make_unique<JobServer>(here, opt);
    server->SetLog([&](const std::string& s) { std::lock_guard<std::mutex> l(logMu); log.push_back(s); });
    fs::create_directories(opt.folder);
    std::ofstream(opt.folder / "job-left-by-a-crash.in") << "x";
    Check(server->Start(err) && server->Running(), "server started " + err);
    const int port = server->Port();
    Check(FilesIn(opt.folder) == 0, "server cleared old job files");
    using Answer = RemoteJobRunner::Answer;
    ServerInfo info;
    std::string fp;
    Check(RemoteJobRunner::Ask(*me, "127.0.0.1", port, info, fp, err) == Answer::Ok && info.name == "Workshop PC" && info.jobs.size() == 2, "server says who it is " + err);
    Check(!info.paired && fp == serverId->Fingerprint(), "and that we aren't paired");

    // ---- Pairing --------------------------------------------------------------
    {
        std::string c1 = Pairing::NewCode(), c2 = Pairing::NewCode(), read;
        Check(c1.size() == 19 && c1 != c2, "codes look like " + c1);
        Check(Pairing::ReadCode("7k3m q9td-x2vbo4hn ", read) && read == "7K3M-Q9TD-X2VB-04HN", "typed loosely: " + read);
        Check(Pairing::ReadCode("ilo0ilo0ilo0ilo0", read) && read == "1100-1100-1100-1100", "letters that look like digits");
        Check(!Pairing::ReadCode("7K3M-Q9TD-X2VB", read) && !Pairing::ReadCode("7K3M-Q9TD-X2VB-84HNN", read) &&
              !Pairing::ReadCode("7K3M-Q9TD-X2VB-84H!", read) && !Pairing::ReadCode("", read), "not codes");

        // Before pairing: nothing but /info and /pair.
        const auto seen = std::make_shared<std::string>();
        auto h = Connect(*me, "127.0.0.1", port, seen);
        const httplib::Headers ours = { { kProtocolHeader, std::to_string(kProtocol) } };
        const std::string id(32, '0');
        auto status = [](const httplib::Result& r) { return r ? r->status : -1; };
        Check(status(h->Post("/jobs", ours, "{}", "application/json")) == 401, "unpaired: no job");
        Check(status(h->Get("/jobs/" + id, ours)) == 401 && status(h->Get("/jobs/" + id + "/result", ours)) == 401, "unpaired: no status, no result");
        Check(status(h->Put("/jobs/" + id + "/input", ours, "x", "application/octet-stream")) == 401, "unpaired: no input");
        Check(status(h->Delete("/jobs/" + id, ours)) == 401 && status(h->Get("/anything", ours)) == 401, "unpaired: nothing else either");
        {
            RemoteJobRunner r(me, "Workshop PC", "127.0.0.1", port, serverId->Fingerprint());
            const SimJob::Files f(dir / "client", "unpaired");
            std::ofstream(f.in) << "x";
            auto j = r.Start(SimJob::Type::Fill3D, f, err);
            const auto st = Finish(*j);
            Check(st.state == State::Failed && st.detail.find("isn't paired") != std::string::npos, "an unpaired app is told: " + st.detail);
            RemoteJobRunner blank(me, "Workshop PC", "127.0.0.1", port, "");
            Check(!blank.Start(SimJob::Type::Fill3D, f, err), "no pairing, no connection: " + err);
            f.RemoveAll();
        }

        Peer p;
        auto pair = [&](const Identity& who, const std::string& code) { return RemoteJobRunner::Pair(who, "127.0.0.1", port, code, "Drawing PC", p, err); };
        Check(!pair(*me, c1), "no code open: " + err);
        std::string code = server->OpenPairing();
        Check(server->PairingSecondsLeft() > 299.0 - 5.0, "a code is open");
        Check(!pair(*me, "hello"), "not a code: " + err);
        Check(!pair(*me, c1) && peers->All().empty(), "the wrong code: " + err);
        for (int i = 0; i < 3; ++i) pair(*stranger, c1);
        Check(server->PairingSecondsLeft() > 0.0, "still open after four wrong ones");
        pair(*stranger, c1);
        Check(server->PairingSecondsLeft() == 0.0 && !pair(*me, code) && peers->All().empty(), "the fifth ends it, even for the right code: " + err);
        code = server->OpenPairing();
        const std::string newer = server->OpenPairing();
        Check(!pair(*me, code), "an older code is no good");
        server->ClosePairing();
        Check(!pair(*me, newer), "nor one that was closed");

        // Someone in between, with a certificate of their own, passing everything on.
        {
            const auto real = std::make_shared<std::string>();
            const auto onward = Connect(*stranger, "127.0.0.1", port, real);
            auto between = MakeServer(*stranger);
            std::string caught;
            between->Get("/info", [&](const httplib::Request&, httplib::Response& r) { auto a = onward->Get("/info"); r.set_content(a->body, "application/json"); });
            between->Post("/pair", [&](const httplib::Request& q, httplib::Response& r)
            {
                caught = q.body;
                auto a = onward->Post("/pair", ours, q.body, "application/json");
                r.status = a->status;
                r.set_content(a->body, "application/json");
            });
            const int bp = between->bind_to_any_port("127.0.0.1");
            std::thread t([&] { between->listen_after_bind(); });
            between->wait_until_ready();
            code = server->OpenPairing();
            const bool fooled = RemoteJobRunner::Pair(*me, "127.0.0.1", bp, code, "Drawing PC", p, err);
            Check(!fooled && !caught.empty() && peers->All().empty(), "someone in between gets nothing: " + err);
            Check(caught.find(code) == std::string::npos, "and never sees the code");
            // One that makes up an answer instead.
            between->stop();
            t.join();
            between = MakeServer(*stranger);
            between->Get("/info", [&](const httplib::Request&, httplib::Response& r) { r.set_content(ToJson(info), "application/json"); });
            between->Post("/pair", [&](const httplib::Request& q, httplib::Response& r) { r.set_content(q.body, "application/json"); });
            const int fp2 = between->bind_to_any_port("127.0.0.1");
            std::thread t2([&] { between->listen_after_bind(); });
            between->wait_until_ready();
            const bool fooled2 = RemoteJobRunner::Pair(*me, "127.0.0.1", fp2, code, "Drawing PC", p, err);
            Check(!fooled2, "a server that doesn't know the code: " + err);
            between->stop();
            t2.join();
        }

        // Badly formed ones.
        auto raw = [&](const std::string& body) { return status(h->Post("/pair", ours, body, "application/json")); };
        const std::string proof(64, 'a');
        Check(raw("{\"protocol\":2,\"name\":\"a\\nb\",\"proof\":\"" + proof + "\"}") == 400, "a name with a line break refused");
        Check(raw("{\"protocol\":2,\"name\":\"\",\"proof\":\"" + proof + "\"}") == 400, "no name refused");
        Check(raw("{\"protocol\":2,\"name\":\"a\",\"proof\":\"x\"}") == 400, "a bad proof refused");
        Check(raw("{\"protocol\":2,\"name\":\"" + std::string(5000, 'a') + "\",\"proof\":\"" + proof + "\"}") == 400, "a long name refused");
        Check(raw(std::string(100000, ' ')) == 413, "an endless message refused");

        code = server->OpenPairing();
        std::string loose = code;
        for (char& ch : loose) ch = ch == '-' ? ' ' : (char)std::tolower((unsigned char)ch);
        Check(pair(*me, loose), "the right code pairs " + err);
        Check(p.fingerprint == serverId->Fingerprint() && p.name == "Workshop PC" && p.address == "127.0.0.1:" + std::to_string(port), "with that server");
        Check(peers->All().size() == 1 && peers->All()[0].fingerprint == me->Fingerprint() && peers->All()[0].name == "Drawing PC", "and it knows us");
        Check(server->PairingSecondsLeft() == 0.0 && !pair(*stranger, code), "the code worked once only: " + err);
        Check(RemoteJobRunner::Ask(*me, "127.0.0.1", port, info, fp, err) == Answer::Ok && info.paired, "now we are paired");
        Check(RemoteJobRunner::Ask(*stranger, "127.0.0.1", port, info, fp, err) == Answer::Ok && !info.paired, "and a stranger isn't");
        PeerList reread(dir / "paired.json");
        Check(reread.Load(err) && reread.All().size() == 1, "it survives a restart");
        std::ofstream(dir / "broken.json") << "{\"paired\":[{\"name\":1}]}";
        PeerList broken(dir / "broken.json");
        Check(!broken.Load(err) && broken.All().empty() && fs::exists(dir / "broken.json.bad"), "a damaged list lets nobody in: " + err);

        // ---- The encryption itself
        httplib::Client plain("127.0.0.1", port);
        plain.set_read_timeout(3);
        const auto pr = plain.Get("/info");
        Check(!pr, "no unencrypted answers");
        httplib::SSLClient nobody("127.0.0.1", port);
        nobody.enable_server_certificate_verification(false);
        Check(!nobody.Get("/info"), "no answer without a certificate");
        const auto s12 = std::make_shared<std::string>();
        auto old = Connect(*me, "127.0.0.1", port, s12);
        SSL_CTX_set_min_proto_version(static_cast<SSL_CTX*>(old->tls_context()), TLS1_2_VERSION);
        SSL_CTX_set_max_proto_version(static_cast<SSL_CTX*>(old->tls_context()), TLS1_2_VERSION);
        Check(!old->Get("/info"), "no older TLS");
        const auto wrong = std::make_shared<std::string>(stranger->Fingerprint());
        auto pinned = Connect(*me, "127.0.0.1", port, wrong);
        const auto wr = pinned->Get("/info");
        Check(!wr && wr.error() == httplib::Error::SSLServerVerification, "another certificate than expected ends the connection");
    }
    // ---- Finding servers, and one that other PCs may use
    {
        std::string host;
        int p = 0;
        Check(ReadAddress(" 192.168.1.20 ", host, p) && host == "192.168.1.20" && p == kDefaultPort, "an address");
        Check(ReadAddress("Workshop-PC.lan:5000", host, p) && host == "Workshop-PC.lan" && p == 5000, "a name with a port");
        for (const char* bad : { "", " ", ":1", "a:", "a:0", "a:65536", "a:1x", "1.2.3", "1.2.3.400", "a b", "http://a", "a/b", "-a", "::1", "a:1:2" })
            Check(!ReadAddress(bad, host, p), std::string("not an address: ") + bad);

        const int udp = 42790;
        Check(FindServers(200, udp).empty(), "nobody to find");
        const std::string name = "J\u00f6rgs \"Werkstatt\"";
        auto a = Announcer::Start(name, 5001, me->Fingerprint(), err, udp);
        Check(a != nullptr, "announcing " + err);
        std::string second;
        Check(!Announcer::Start("B", 5002, me->Fingerprint(), second, udp), "one per port: " + second);
        const auto found = FindServers(400, udp);
        Check(found.size() == 1 && found[0].name == name && found[0].port == 5001 && found[0].fingerprint == me->Fingerprint() &&
              found[0].thisPC && found[0].host == "127.0.0.1", "found, once, as this PC's");
        a.reset();
        Check(FindServers(200, udp).empty(), "and gone again");

        JobServer::Options wide = opt;
        wide.network = true;
        wide.folder = dir / "wide";
        JobServer open(here, wide);
        Check(open.Start(err), "a server for the network " + err);
        const auto nics = Nics();
        for (const Nic& n : nics)
            Check(RemoteJobRunner::Ask(*me, n.address, open.Port(), info, fp, err) == Answer::Ok && fp == serverId->Fingerprint(), "answers at " + n.address);
        if (!nics.empty())
            Check(RemoteJobRunner::Ask(*me, nics[0].address, port, info, fp, err) == Answer::Nobody, "the other one doesn't");
    }
    // ---- A server from before encryption
    {
        httplib::Server v1;
        v1.Get("/v1/info", [](const httplib::Request&, httplib::Response& r) { r.set_content("{\"protocol\":1}", "application/json"); });
        const int p1 = v1.bind_to_any_port("127.0.0.1");
        std::thread t([&] { v1.listen_after_bind(); });
        v1.wait_until_ready();
        const auto t0 = Steady::now();
        const bool told = RemoteJobRunner::Ask(*me, "127.0.0.1", p1, info, fp, err) == Answer::OtherVersion;
        Check(told, "the first version of the server, in " + std::to_string(Since(t0)) + " s: " + err);
        v1.stop();
        t.join();
        Check(RemoteJobRunner::Ask(*me, "127.0.0.1", p1, info, fp, err) == Answer::Nobody, "nobody there: " + err);
    }
    const std::string known = serverId->Fingerprint();
    RemoteJobRunner there(me, "Workshop PC", "127.0.0.1", port, known);
    const SampleJob::Case c = SampleJob::Plate(true);
    const SimJob::Files job(dir / "client", "job-1");
    Check(Flow3D::WriteFillInput(job.in, c.mesh, c.bc, c.setup, err), "job written " + err);
    const std::string input = Load(job.in);

    // ---- Same result as here ----------------------------------------------------
    {
        auto j = there.Start(SimJob::Type::Fill3D, job, err);
        double last = -1.0;
        bool forward = true, moved = false;
        std::vector<std::string> said;
        SimJob::Status st;
        while (st = j->Poll(), !SimJob::Ended(st.state))
        {
            if (st.state == State::Running) { forward = forward && st.fraction >= last; last = st.fraction; moved = moved || (last > 0.0 && last < 1.0); }
            else if (said.empty() || said.back() != st.detail) said.push_back(st.detail);
            Pause(5);
        }
        Check(st.state == State::Finished, "fill finished on the server " + st.detail);
        Check(forward && moved, "progress moved, and only forward");
        Check(!said.empty() && said.front().rfind("Connecting", 0) == 0, "it said what it was doing: " + (said.empty() ? "" : said.back()));
        Flow3D::FillResult r;
        Check(Flow3D::ReadFillOutput(job.out, c.mesh, c.bc, c.setup, r, err), "result read " + err);
        const Flow3D::FillResult direct = Flow3D::RunIsothermalFill(c.mesh, TetMesh::TetFaceNeighbours(c.mesh), c.bc, c.setup);
        Check(direct.ok && Bytes(direct, dir / "a") == Bytes(r, dir / "a"), "identical to the direct solve");
        job.RemoveOutput();
        Check(Until([&] { return FilesIn(opt.folder) == 0; }, 5.0), "server kept no files of it");
        const auto jobs = server->Jobs();
        Check(jobs.size() == 1 && jobs[0].status.stage == Stage::Finished && jobs[0].inputBytes == input.size(), "it stays in the server's list");
    }
    // ---- A mesh job (this build has no mesher: the answer must say so) ---------
    {
        TetMesh::Surface s;
        s.verts = { 0,0,0, 1,0,0, 0,1,0, 0,0,1 };
        s.tris = { 0,2,1, 0,1,3, 0,3,2, 1,2,3 };
        const SimJob::Files m(dir / "client", "mesh-1");
        TetMesh::WriteJobInput(m.in, s, {}, err);
        auto j = there.Start(SimJob::Type::MeshTet, m, err);
        const SimJob::Status st = Finish(*j);
        TetMesh::JobResult r;
        const bool read = TetMesh::ReadJobOutput(m.out, r, err);
        Check(st.state == State::Finished && read, "mesh job answered: " + r.message + st.detail);
        m.RemoveAll();
    }

    // ---- Queue and cancel -------------------------------------------------------
    {
        const SimJob::Files job2(dir / "client", "job-2");
        fs::copy_file(job.in, job2.in, fs::copy_options::overwrite_existing);
        auto a = there.Start(SimJob::Type::Fill3D, job, err);
        Check(Until([&] { return a->Poll().fraction > 0.0; }, 20.0), "first job running");
        auto b = there.Start(SimJob::Type::Fill3D, job2, err);
        const bool waits = Until([&] { return b->Poll().detail.find("1 job ahead") != std::string::npos; }, 10.0);
        Check(waits, "second waits its turn: " + b->Poll().detail);
        auto t = Steady::now();
        b->Cancel();
        Check(Finish(*b).state == State::Cancelled && Since(t) < 2.5, "cancelled in the queue");
        t = Steady::now();
        a->Cancel();
        Check(Finish(*a).state == State::Cancelled && Since(t) < 2.5 && !fs::exists(job.out), "cancelled while running, in " + std::to_string(Since(t)) + " s");
        Check(Until([&] { for (const auto& j : server->Jobs()) if (!Ended(j.status.stage)) return false; return true; }, 5.0), "the server stopped both");
        Check(Until([&] { return FilesIn(opt.folder) == 0; }, 5.0), "and kept no files");
        job2.RemoveAll();
    }
    {
        auto a = there.Start(SimJob::Type::Fill3D, job, err);
        Until([&] { return a->Poll().fraction > 0.0; }, 20.0);
        for (const auto& j : server->Jobs()) if (j.status.stage == Stage::Running) server->Cancel(j.status.id);
        const SimJob::Status st = Finish(*a);
        Check(st.state == State::Failed && st.detail.find("cancelled on the server") != std::string::npos, "cancelled at the server: " + st.detail);
    }
    {
#ifdef _WIN32
        _putenv("NET_TEST_CRASH=1");
#else
        setenv("NET_TEST_CRASH", "1", 1);
#endif
        auto a = there.Start(SimJob::Type::Fill3D, job, err);
        const SimJob::Status st = Finish(*a);
        Check(st.state == State::Failed && st.detail.find("stopped unexpectedly") != std::string::npos, "worker crash: " + st.detail);
#ifdef _WIN32
        _putenv("NET_TEST_CRASH=");
#else
        unsetenv("NET_TEST_CRASH");
#endif
        Check(server->Running(), "the server survives it");
    }

    // ---- Requests a client of ours would never make -------------------------------
    {
        const auto conn = Connect(*me, "127.0.0.1", port, std::make_shared<std::string>(known));
        httplib::SSLClient& h = *conn;
        const httplib::Headers ours = { { kProtocolHeader, "2" } };
        auto post = [&](const std::string& body, httplib::Headers hd) { auto r = h.Post("/jobs", hd, body, "application/json"); return r ? r->status : -1; };
        auto why = [&](const std::string& body) { auto r = h.Post("/jobs", ours, body, "application/json"); return r ? std::to_string(r->status) + " " + ErrorFromJson(r->body) : std::string("no answer"); };
        const std::string sha(64, 'a');
        const std::string good = "{\"protocol\":2,\"type\":\"flow.fill3d\",\"inputBytes\":10,\"inputSha256\":\"" + sha + "\"}";
        auto with = [&](const std::string& from, const std::string& to) { std::string s = good; s.replace(s.find(from), from.size(), to); return s; };
        auto refused = [&](const char* what, const std::string& body) { const std::string w = why(body); Check(w.rfind("400 ", 0) == 0, std::string(what) + " refused: " + w); };
        refused("a job type not on the list", with("flow.fill3d", "shell.run"));
        refused("an unknown field", with("}", ",\"command\":\"calc.exe\"}"));
        refused("a missing field", with("\"inputBytes\":10,", ""));
        refused("a negative size", with(":10,", ":-10,"));
        refused("a size that isn't a whole number", with(":10,", ":1e3,"));
        refused("a bad hash", with(sha, "../../etc"));
        refused("another protocol version", with("\"protocol\":2", "\"protocol\":1"));
        refused("not JSON", "hello");
        refused("deeply nested JSON", std::string(60000, '['));
        Check(post(with(":10,", ":99999999999999,"), ours) == 413, "a job over the size limit refused");
        Check(post(good + std::string(100000, ' '), ours) == 413, "an endless message refused");
        Check(post(good, {}) == 400, "a request without our header refused");
        Check(post(good, { { kProtocolHeader, "2" }, { "Origin", "https://example.com" } }) == 403, "a web page refused");
        auto r = h.Get("/jobs/" + std::string(32, '0'), ours);
        Check(r && r->status == 404, "a job that isn't there");
        r = h.Get("/jobs/..%2f..%2fetc%2fpasswd", ours);
        Check(r && r->status == 404, "a path instead of a job");
        r = h.Get("/index.html", ours);
        Check(r && r->status == 404 && !ErrorFromJson(r->body).empty(), "nothing else is served");

        // Damaged and oversized uploads.
        auto create = [&](uint64_t bytes, const std::string& hash)
        {
            JobRequest q;
            q.type = SimJob::Type::Fill3D; q.inputBytes = bytes; q.inputSha256 = hash;
            JobStatus s;
            auto a = h.Post("/jobs", ours, ToJson(q), "application/json");
            if (a && a->status == 201) FromJson(a->body, s, err);
            return s.id;
        };
        Sha256 good10;
        good10.Add("0123456789", 10);
        const std::string hash10 = good10.Hex();
        std::string id = create(10, hash10);
        r = h.Put("/jobs/" + id + "/input", ours, "0123456780", "application/octet-stream");
        Check(r && r->status == 422, "an input that changed on the way refused: " + (r ? ErrorFromJson(r->body) : ""));
        id = create(10, hash10);
        r = h.Put("/jobs/" + id + "/input", ours, std::string(5000, 'x'), "application/octet-stream");
        Check(!r || r->status >= 400, "an input larger than announced refused");
        id = create(10, hash10);
        r = h.Put("/jobs/" + id + "/input", ours, "0123456789", "application/octet-stream");
        Check(r && r->status == 200, "a whole one accepted");
        // It isn't a job file: the worker must say so.
        JobStatus s;
        Check(Until([&] { auto g = h.Get("/jobs/" + id, ours); return g && FromJson(g->body, s, err) && Ended(s.stage); }, 20.0) &&
              s.stage == Stage::Finished && s.exitCode == TetMesh::StatusBadJobFile, "a file that isn't a job is caught by the worker");
        r = h.Put("/jobs/" + id + "/input", ours, "0123456789", "application/octet-stream");
        Check(r && r->status == 409, "a second input refused");
        // Another paired program can't touch it.
        Peer other;
        Check(RemoteJobRunner::Pair(*stranger, "127.0.0.1", port, server->OpenPairing(), "Other PC", other, err), "a second program paired " + err);
        const auto theirs = Connect(*stranger, "127.0.0.1", port, std::make_shared<std::string>(known));
        auto x = theirs->Get("/jobs/" + id, ours);
        auto y = theirs->Get("/jobs/" + id + "/result", ours);
        auto z = theirs->Delete("/jobs/" + id, ours);
        Check(x && y && z && x->status == 404 && y->status == 404 && z->status == 404, "another program can't see, fetch or cancel our job");
        h.Delete("/jobs/" + id, ours);
        // Removed in the middle of a connection, with a job waiting.
        JobRequest q;
        q.type = SimJob::Type::Fill3D; q.inputBytes = 10; q.inputSha256 = hash10;
        x = theirs->Post("/jobs", ours, ToJson(q), "application/json");
        const bool had = x && x->status == 201;
        Check(server->Unpair(stranger->Fingerprint(), err) && peers->All().size() == 1, "removed");
        const auto left = server->Jobs();
        Check(had && left.back().from == "Other PC" && left.back().status.stage == Stage::Cancelled, "its job is cancelled");
        x = theirs->Post("/jobs", ours, ToJson(q), "application/json");
        Check(x && x->status == 401, "and its open connection is no use any more");
        std::vector<std::string> ids;
        for (int k = 0; k < 3; ++k) ids.push_back(create(10, hash10));
        Check(post(good, ours) == 503, "a full queue refused");
        for (const std::string& x : ids) h.Delete("/jobs/" + x, ours);
        Check(server->Running() && FilesIn(opt.folder) == 0, "the server is fine and kept nothing");
    }

    // ---- Second server, stop, start ----------------------------------------------
    {
        JobServer::Options o2 = opt;
        o2.port = port;
        o2.folder = dir / "second";
        JobServer second(here, o2);
        const bool started = second.Start(err);
        Check(!started, "a second server on the same port refused: " + err);

        auto a = there.Start(SimJob::Type::Fill3D, job, err);
        Until([&] { return a->Poll().fraction > 0.0; }, 20.0);
        auto t = Steady::now();
        server->Stop();
        Check(Since(t) < 3.0 && !server->Running(), "stopped mid-job in " + std::to_string(Since(t)) + " s");
        t = Steady::now();
        const SimJob::Status st = Finish(*a);
        Check(st.state == State::Failed, "the client is told after " + std::to_string(Since(t)) + " s: " + st.detail);
        a = there.Start(SimJob::Type::Fill3D, job, err);
        const SimJob::Status st2 = Finish(*a);
        Check(st2.state == State::Failed, "no server: " + st2.detail);
        a = there.Start(SimJob::Type::Fill3D, job, err);
        a->Cancel();
        Check(Finish(*a).state == State::Cancelled, "cancel with no server");
        err.clear();
        Check(server->Start(err), "started again");
        RemoteJobRunner again(me, "Workshop PC", "127.0.0.1", server->Port(), known);
        a = again.Start(SimJob::Type::Fill3D, job, err);
        Check(Finish(*a).state == State::Finished, "and works");
        job.RemoveOutput();
    }
    // ---- Limits ----------------------------------------------------------------------
    {
        server->Stop();
        opt.maxJobSeconds = 0.3;
        opt.inputWaitSeconds = 0.5;
        opt.keepSeconds = 1.0;
        opt.types = { SimJob::Type::MeshTet };
        JobServer strict(here, opt);
        Check(strict.Start(err), "strict server started");
        RemoteJobRunner r(me, "Workshop PC", "127.0.0.1", strict.Port(), known);
        auto a = r.Start(SimJob::Type::Fill3D, job, err);
        SimJob::Status st = Finish(*a);
        Check(st.state == State::Failed && st.detail.find("doesn't run") != std::string::npos, "a type it doesn't offer: " + st.detail);
        strict.Stop();
        opt.types = { SimJob::Type::Fill3D };
        JobServer timed(here, opt);
        Check(timed.Start(err), "server with a time limit started");
        RemoteJobRunner r2(me, "Workshop PC", "127.0.0.1", timed.Port(), known);
        a = r2.Start(SimJob::Type::Fill3D, job, err);
        st = Finish(*a);
        timed.Stop();
        Check(strict.Start(err), "first one started again");
        Check(st.state == State::Failed && st.detail.find("time limit") != std::string::npos, "time limit: " + st.detail);
        opt.codeSeconds = 0.2;
        {
            const auto id2 = Identity::Load(keys / "other-server.dat", note, err);
            JobServer::Options o3 = opt;
            o3.identity = id2;
            o3.folder = dir / "third";
            JobServer replaced(here, o3);
            Check(replaced.Start(err), "a server with another identity started");
            RemoteJobRunner fooled(me, "Workshop PC", "127.0.0.1", replaced.Port(), known);
            auto j = fooled.Start(SimJob::Type::Fill3D, job, err);
            const SimJob::Status s3 = Finish(*j);
            Check(s3.state == State::Failed && s3.detail.find("isn't the server you paired with") != std::string::npos && replaced.Jobs().empty(), "gets no job: " + s3.detail);
            const std::string brief = replaced.OpenPairing();
            Pause(300);
            Peer p;
            Check(!RemoteJobRunner::Pair(*stranger, "127.0.0.1", replaced.Port(), brief, "x", p, err) && replaced.PairingSecondsLeft() == 0.0, "a code past its time: " + err);
        }
        const auto conn = Connect(*me, "127.0.0.1", strict.Port(), std::make_shared<std::string>(known));
        httplib::SSLClient& h = *conn;
        const std::string body = "{\"protocol\":2,\"type\":\"mesh.tet\",\"inputBytes\":10,\"inputSha256\":\"" + std::string(64, 'a') + "\"}";
        auto p = h.Post("/jobs", { { kProtocolHeader, "2" } }, body, "application/json");
        const bool gaveUp = Until([&] { const auto v = strict.Jobs(); return v.back().status.stage == Stage::Failed; }, 5.0);
        Check(p && p->status == 201 && gaveUp, "an input that never comes: " + strict.Jobs().back().status.detail);
    }
    job.RemoveAll();
    server.reset();
    Check(FilesIn(opt.folder) == 0 && FilesIn(dir / "client") == 0, "no files left anywhere");
    std::printf("      server log, first lines:\n");
    for (size_t i = 0; i < log.size() && i < 12; ++i) std::printf("        %s\n", log[i].c_str());
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
