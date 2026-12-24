// net_test.cpp — JobServer and RemoteJobRunner together, over the real network
// stack on this PC, with this program as the worker (as Mould3r and the server
// launch themselves).
//
// No wx / GL / OCC. Usage: net_test <scratch folder>
#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0A00
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif
#include "../third_party/httplib/httplib.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#include "Fill3DJob.h"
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
    LocalJobRunner here(exe);
    JobServer::Options opt;
    opt.name = "Workshop PC";
    opt.version = "test";
    opt.port = 0;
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
    ServerInfo info;
    Check(RemoteJobRunner::Ask("127.0.0.1", port, info, err) && info.name == "Workshop PC" && info.jobs.size() == 2, "server says who it is " + err);

    RemoteJobRunner there("Workshop PC", "127.0.0.1", port);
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
        httplib::Client h("127.0.0.1", port);
        const httplib::Headers ours = { { kProtocolHeader, "1" } };
        auto post = [&](const std::string& body, httplib::Headers hd) { auto r = h.Post("/v1/jobs", hd, body, "application/json"); return r ? r->status : -1; };
        auto why = [&](const std::string& body) { auto r = h.Post("/v1/jobs", ours, body, "application/json"); return r ? std::to_string(r->status) + " " + ErrorFromJson(r->body) : std::string("no answer"); };
        const std::string sha(64, 'a');
        const std::string good = "{\"protocol\":1,\"type\":\"flow.fill3d\",\"inputBytes\":10,\"inputSha256\":\"" + sha + "\"}";
        auto with = [&](const std::string& from, const std::string& to) { std::string s = good; s.replace(s.find(from), from.size(), to); return s; };
        auto refused = [&](const char* what, const std::string& body) { const std::string w = why(body); Check(w.rfind("400 ", 0) == 0, std::string(what) + " refused: " + w); };
        refused("a job type not on the list", with("flow.fill3d", "shell.run"));
        refused("an unknown field", with("}", ",\"command\":\"calc.exe\"}"));
        refused("a missing field", with("\"inputBytes\":10,", ""));
        refused("a negative size", with(":10,", ":-10,"));
        refused("a size that isn't a whole number", with(":10,", ":1e3,"));
        refused("a bad hash", with(sha, "../../etc"));
        refused("another protocol version", with("\"protocol\":1", "\"protocol\":2"));
        refused("not JSON", "hello");
        refused("deeply nested JSON", std::string(60000, '['));
        Check(post(with(":10,", ":99999999999999,"), ours) == 413, "a job over the size limit refused");
        Check(post(good + std::string(100000, ' '), ours) == 413, "an endless message refused");
        Check(post(good, {}) == 400, "a request without our header refused");
        Check(post(good, { { kProtocolHeader, "1" }, { "Origin", "https://example.com" } }) == 403, "a web page refused");
        Check(post(good, { { kProtocolHeader, "1" }, { "Host", "evil.example:" + std::to_string(port) } }) == 403, "another host name refused");
        auto r = h.Get("/v1/jobs/" + std::string(32, '0'), ours);
        Check(r && r->status == 404, "a job that isn't there");
        r = h.Get("/v1/jobs/..%2f..%2fetc%2fpasswd", ours);
        Check(r && r->status == 404, "a path instead of a job");
        r = h.Get("/index.html", ours);
        Check(r && r->status == 404 && !ErrorFromJson(r->body).empty(), "nothing else is served");

        // Damaged and oversized uploads.
        auto create = [&](uint64_t bytes, const std::string& hash)
        {
            JobRequest q;
            q.type = SimJob::Type::Fill3D; q.inputBytes = bytes; q.inputSha256 = hash;
            JobStatus s;
            auto a = h.Post("/v1/jobs", ours, ToJson(q), "application/json");
            if (a && a->status == 201) FromJson(a->body, s, err);
            return s.id;
        };
        Sha256 good10;
        good10.Add("0123456789", 10);
        const std::string hash10 = good10.Hex();
        std::string id = create(10, hash10);
        r = h.Put("/v1/jobs/" + id + "/input", ours, "0123456780", "application/octet-stream");
        Check(r && r->status == 422, "an input that changed on the way refused: " + (r ? ErrorFromJson(r->body) : ""));
        id = create(10, hash10);
        r = h.Put("/v1/jobs/" + id + "/input", ours, std::string(5000, 'x'), "application/octet-stream");
        Check(!r || r->status >= 400, "an input larger than announced refused");
        id = create(10, hash10);
        r = h.Put("/v1/jobs/" + id + "/input", ours, "0123456789", "application/octet-stream");
        Check(r && r->status == 200, "a whole one accepted");
        // It isn't a job file: the worker must say so.
        JobStatus s;
        Check(Until([&] { auto g = h.Get("/v1/jobs/" + id, ours); return g && FromJson(g->body, s, err) && Ended(s.stage); }, 20.0) &&
              s.stage == Stage::Finished && s.exitCode == TetMesh::StatusBadJobFile, "a file that isn't a job is caught by the worker");
        r = h.Put("/v1/jobs/" + id + "/input", ours, "0123456789", "application/octet-stream");
        Check(r && r->status == 409, "a second input refused");
        h.Delete("/v1/jobs/" + id, ours);
        std::vector<std::string> ids;
        for (int k = 0; k < 3; ++k) ids.push_back(create(10, hash10));
        Check(post(good, ours) == 503, "a full queue refused");
        for (const std::string& x : ids) h.Delete("/v1/jobs/" + x, ours);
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
        RemoteJobRunner again("Workshop PC", "127.0.0.1", server->Port());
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
        RemoteJobRunner r("Workshop PC", "127.0.0.1", strict.Port());
        auto a = r.Start(SimJob::Type::Fill3D, job, err);
        SimJob::Status st = Finish(*a);
        Check(st.state == State::Failed && st.detail.find("doesn't run") != std::string::npos, "a type it doesn't offer: " + st.detail);
        strict.Stop();
        opt.types = { SimJob::Type::Fill3D };
        JobServer timed(here, opt);
        Check(timed.Start(err), "server with a time limit started");
        RemoteJobRunner r2("Workshop PC", "127.0.0.1", timed.Port());
        a = r2.Start(SimJob::Type::Fill3D, job, err);
        st = Finish(*a);
        timed.Stop();
        Check(strict.Start(err), "first one started again");
        Check(st.state == State::Failed && st.detail.find("time limit") != std::string::npos, "time limit: " + st.detail);
        httplib::Client h("127.0.0.1", strict.Port());
        const std::string body = "{\"protocol\":1,\"type\":\"mesh.tet\",\"inputBytes\":10,\"inputSha256\":\"" + std::string(64, 'a') + "\"}";
        auto p = h.Post("/v1/jobs", { { kProtocolHeader, "1" } }, body, "application/json");
        const bool gaveUp = Until([&] { const auto v = strict.Jobs(); return v.back().status.stage == Stage::Failed; }, 5.0);
        Check(p && p->status == 201 && gaveUp, "an input that never comes: " + strict.Jobs().back().status.detail);
    }
    job.RemoveAll();
    server.reset();
    Check(FilesIn(opt.folder) == 0 && FilesIn(dir / "client") == 0, "no files left anywhere");
    std::printf("      server log, first lines:\n");
    for (size_t i = 0; i < log.size() && i < 5; ++i) std::printf("        %s\n", log[i].c_str());
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
