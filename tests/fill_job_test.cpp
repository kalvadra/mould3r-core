// fill_job_test.cpp — the 3D worker job files (Fill3DJob, TetMeshJob) and
// running them in a worker process (SimJob, LocalJobRunner).
//
//  1. A fill solved straight from memory and the same fill solved through the
//     job files give the same result (isothermal, and thermal + packing).
//  2. Damaged job files are refused, never crashed on: cut short, with random
//     bytes changed, with impossible counts, with indices out of range.
//  3. The local runner: this program launches ITSELF as the worker, as Mould3r
//     does. Same result again; Cancel, a crash, a program that isn't there
//     and an abandoned job all end the way SimJob.h says.
//
// No wx / GL / OCC. Usage: fill_job_test <scratch folder>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "Fill3DJob.h"
#include "LocalJobRunner.h"
#include "MeshWorker.h"
#include "SampleJob.h"

namespace fs = std::filesystem;
using namespace Flow3D;
using Case = SampleJob::Case;

namespace
{
    int g_failed = 0;
    void Check(bool ok, const std::string& what)
    {
        std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
        if (!ok) ++g_failed;
    }
    std::vector<char> Load(const fs::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
    }
    void Save(const fs::path& p, const std::vector<char>& b)
    {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f.write(b.data(), (std::streamsize)b.size());
    }

    // The result as bytes, without the run times.
    std::vector<char> Bytes(FillResult r, const fs::path& scratch)
    {
        r.stats.solveSeconds = r.stats.totalSeconds = r.stats.thermalSeconds = 0.0;
        std::string e;
        WriteFillOutput(scratch, r, e);
        return Load(scratch);
    }
}

// Wide arguments on Windows, so paths in any language survive, as in Mould3r.
#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    if (argc >= 4)   // launched by section 3 below
    {
        if (std::getenv("FILL_JOB_TEST_CRASH")) std::abort();
        const std::string sw = fs::path(argv[1]).string();
        if (sw == kFillWorkerSwitch) return RunFillWorker(argv[2], argv[3]);
        if (sw == kMeshWorkerSwitch) return RunMeshWorker(argv[2], argv[3]);
#ifndef _WIN32
        if (sw == "--die")   // section 3: start a job, and be killed while it runs
        {
            LocalJobRunner runner(fs::absolute(argv[0]));
            SimJob::Files files(fs::path(argv[2]), argv[3]);
            std::string why;
            const auto j = runner.Start(SimJob::Type::Fill3D, files, why);
            while (j && j->Poll().fraction <= 0.0 && !SimJob::Ended(j->Poll().state)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            ::kill(::getpid(), SIGKILL);
        }
#endif
        return 99;
    }
    const fs::path dir = argc > 1 ? fs::absolute(argv[1]) : fs::absolute("fill-job-test");
    fs::create_directories(dir);
    const fs::path in = dir / "fill.in", out = dir / "fill.out", tmp = dir / "scratch";
    std::string err;

    // ---- 1. Same result either way ------------------------------------------
    for (bool thermal : { false, true })
    {
        const std::string name = thermal ? "thermal + packing" : "isothermal";
        const Case c = SampleJob::Plate(thermal);
        const FillResult direct = RunIsothermalFill(c.mesh, TetMesh::TetFaceNeighbours(c.mesh), c.bc, c.setup);
        std::printf("      %zu elements, %d steps, %.3f s, %.2f MPa, pack %d: %s\n", c.mesh.TetCount(), direct.stats.steps,
                    direct.endTimeS, direct.maxInletMPa, (int)direct.pack.ran, direct.message.c_str());
        Check(direct.ok && direct.pack.ran == thermal, name + ": the direct solve ran");

        fs::remove(out);
        FillResult viaFile;
        Check(WriteFillInput(in, c.mesh, c.bc, c.setup, err), name + ": job written");
        Check(RunFillWorker(in, out) == 0, name + ": worker finished");
        Check(ReadFillOutput(out, c.mesh, c.bc, c.setup, viaFile, err), name + ": result read " + err);
        Check(Bytes(direct, tmp) == Bytes(viaFile, tmp), name + ": identical to the direct solve");
        double f = -1.0, t = -1.0;
        Check(SimJob::ReadProgress(SimJob::ProgressPath(out), f, t) && f >= 0.0 && f <= 1.0, name + ": progress was reported");
    }

    // A full shot: the machine feeds the mesh itself, with no runners or gates in
    // between. Once it has cooled so far that no pressure is left anywhere, only
    // the velocities are unknown, which used to crash the solver.
    {
        Case c = SampleJob::Plate(true);
        c.setup.netNodes = 1;
        c.setup.sourceNode = 0;
        c.setup.netNodeLabels = { "Sprue inlet" };
        c.setup.regionNetNode = { 0 };
        c.setup.beams.clear();
        c.setup.pack.gateRadiusMm.clear();
        c.setup.pack.packPressureMPa = 1.0;   // barely packed: the melt soon shrinks away from every wall
        c.setup.pack.holdTimeS = 0.05;
        const FillResult r = RunIsothermalFill(c.mesh, TetMesh::TetFaceNeighbours(c.mesh), c.bc, c.setup);
        float left = -1.0f;   // the pressure at the end
        if (r.ok && !r.framePressureMPa.empty()) for (float p : r.framePressureMPa.back()) left = std::max(left, p);
        Check(r.ok && r.pack.ran && r.pack.ejectReached && left == 0.0f, "full shot: cooled to ejection with no pressure left: " + r.pack.message);
    }

    // ---- 2. Damaged files --------------------------------------------------------
    const Case c = SampleJob::Plate(true);
    std::mt19937 rng(7);
    TetMesh::Mesh m; Boundary b; FillSetup s; FillResult r;
    auto readIn = [&](const fs::path& p) { return ReadFillInput(p, m, b, s, err); };
    auto readOut = [&](const fs::path& p) { return ReadFillOutput(p, c.mesh, c.bc, c.setup, r, err); };

    TetMesh::Surface surf;
    surf.verts = { 0,0,0, 1,0,0, 0,1,0, 0,0,1 };
    surf.tris = { 0,2,1, 0,1,3, 0,3,2, 1,2,3 };
    TetMesh::Params prm, prm2;
    TetMesh::Surface surf2;
    const fs::path meshIn = dir / "mesh.in";
    Check(TetMesh::WriteJobInput(meshIn, surf, prm, err) && TetMesh::ReadJobInput(meshIn, surf2, prm2, err) &&
          surf2.verts == surf.verts && surf2.tris == surf.tris, "mesh job round trip");
    auto readMesh = [&](const fs::path& p) { return TetMesh::ReadJobInput(p, surf2, prm2, err); };

    struct Target { const char* name; fs::path file; std::function<bool(const fs::path&)> read; };
    for (const Target& T : { Target{ "fill job", in, readIn }, Target{ "fill result", out, readOut }, Target{ "mesh job", meshIn, readMesh } })
    {
        const std::vector<char> good = Load(T.file);
        Check(T.read(T.file), std::string(T.name) + ": the good file reads");
        bool refused = true;
        for (int k = 0; k < 200; ++k)
        {
            std::vector<char> cut(good.begin(), good.begin() + (std::ptrdiff_t)(rng() % good.size()));
            Save(tmp, cut);
            refused = refused && !T.read(tmp);
        }
        Check(refused, std::string(T.name) + ": 200 cut-off files all refused");
        int refusals = 0;
        for (int k = 0; k < 600; ++k)   // half of them in the first 2 KB, where the counts are
        {
            std::vector<char> hit = good;
            const size_t span = k % 2 ? hit.size() : std::min<size_t>(hit.size(), 2048);
            for (int q = 0; q < 8; ++q) hit[rng() % span] = (char)rng();
            Save(tmp, hit);
            if (!T.read(tmp)) ++refusals;   // a changed value can still be a valid one; it must only not crash
        }
        Check(true, std::string(T.name) + ": 600 files with random damage survived, " + std::to_string(refusals) + " refused");
    }

    auto put = [](std::vector<char>& v, size_t at, auto value) { std::memcpy(v.data() + at, &value, sizeof(value)); };
    std::vector<char> big = Load(meshIn);
    put(big, 8 + 24 + 12, (uint64_t)1 << 34);     // the vertex count
    Save(tmp, big);
    Check(!readMesh(tmp), "mesh job asking for 128 GB is refused");
    surf.tris[4] = 99;
    TetMesh::WriteJobInput(meshIn, surf, prm, err);
    const bool refusedIndex = !readMesh(meshIn);
    Check(refusedIndex, "mesh job with a missing vertex is refused: " + err);

    auto refuse = [&](const char* what, const std::function<void(Case&)>& spoil)
    {
        Case x = c;
        spoil(x);
        WriteFillInput(tmp, x.mesh, x.bc, x.setup, err);
        const bool ok = !readIn(tmp);
        Check(ok, std::string("fill job, ") + what + ": " + err);
    };
    refuse("element vertex out of range", [](Case& x) { x.mesh.tets[7] = 1 << 30; });
    refuse("negative element vertex", [](Case& x) { x.mesh.tets[7] = -1; });
    refuse("region out of range", [](Case& x) { x.bc.slotRegion[0] = 5; });
    refuse("unknown face kind", [](Case& x) { x.bc.slotTag[0] = 9; });
    refuse("runner off the network", [](Case& x) { x.setup.beams[1].b = 3; });
    refuse("inlet off the network", [](Case& x) { x.setup.regionNetNode[0] = 12; });
    refuse("huge network", [](Case& x) { x.setup.netNodes = 2000000000; });
    refuse("setting not a number", [](Case& x) { x.setup.thermal.wallK = std::nan(""); });
    refuse("no steps", [](Case& x) { x.setup.targetSteps = 0; });

    // ---- 3. In a worker process ------------------------------------------------
    err.clear();
    using SimJob::State;
    using Clock = std::chrono::steady_clock;
    auto since = [](Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); };
    auto pause = [] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); };
    fs::path exe = fs::absolute(argv[0]);
    if (!fs::exists(exe)) exe += ".exe";
    LocalJobRunner here(exe);
    // A folder with spaces and accents: a Windows user name can have both.
    const SimJob::Files job(dir / fs::path(u8"J\u00f6rg \u5c71 jobs"), "job-1");
    auto finish = [&](SimJob::Job& j)
    {
        SimJob::Status st;
        while (st = j.Poll(), !SimJob::Ended(st.state)) pause();
        return st;
    };

    {
        Check(WriteFillInput(job.in, c.mesh, c.bc, c.setup, err), "runner: job written " + err);
        auto j = here.Start(SimJob::Type::Fill3D, job, err);
        Check(j != nullptr, "runner: started " + err);
        if (!j) return 1;
        double last = -1.0;
        bool forward = true, moved = false;
        SimJob::Status st;
        while (st = j->Poll(), !SimJob::Ended(st.state))
        {
            forward = forward && st.fraction >= last;
            moved = moved || (st.fraction > 0.0 && st.fraction < 1.0);
            last = st.fraction;
            pause();
        }
        Check(st.state == State::Finished && st.exitCode == 0, "runner: finished " + st.detail);
        Check(forward && moved, "runner: progress moved, and only forward");
        Check(ReadFillOutput(job.out, c.mesh, c.bc, c.setup, r, err), "runner: result read " + err);
        const FillResult direct = RunIsothermalFill(c.mesh, TetMesh::TetFaceNeighbours(c.mesh), c.bc, c.setup);
        Check(Bytes(direct, tmp) == Bytes(r, tmp), "runner: identical to the direct solve");
        Check(j->Poll().state == State::Finished, "runner: still Finished when asked again");
        job.RemoveOutput();
    }
    {
        auto j = here.Start(SimJob::Type::Fill3D, job, err);
        while (j->Poll().fraction <= 0.0 && !SimJob::Ended(j->Poll().state)) pause();   // let it get going
        const auto t = Clock::now();
        j->Cancel();
        const State s0 = finish(*j).state;
        const double took = since(t);
        Check(s0 == State::Cancelled && !fs::exists(job.out), "runner: cancelled");
        Check(took < 2.0, "runner: Cancel took " + std::to_string(took) + " s");
        job.RemoveOutput();
    }
    {
        auto j = here.Start(SimJob::Type::Fill3D, job, err);
        while (j->Poll().fraction <= 0.0 && !SimJob::Ended(j->Poll().state)) pause();
        const auto t = Clock::now();
        j.reset();
        const double took = since(t);
        // Nothing is left writing to the job's files.
        double f0 = 0.0, f1 = 0.0, x = 0.0;
        SimJob::ReadProgress(SimJob::ProgressPath(job.out), f0, x);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        SimJob::ReadProgress(SimJob::ProgressPath(job.out), f1, x);
        Check(took < 2.0 && f0 == f1 && !fs::exists(job.out), "runner: an abandoned job is stopped");
        job.RemoveOutput();
        Check(!fs::exists(SimJob::ProgressPath(job.out)), "runner: its files can be removed");
    }
    {
#ifdef _WIN32
        _putenv("FILL_JOB_TEST_CRASH=1");
#else
        setenv("FILL_JOB_TEST_CRASH", "1", 1);
#endif
        auto j = here.Start(SimJob::Type::MeshTet, job, err);
        const SimJob::Status st = finish(*j);
        Check(st.state == State::Failed && !st.detail.empty() && fs::exists(job.in), "runner, crash: " + st.detail);
#ifdef _WIN32
        _putenv("FILL_JOB_TEST_CRASH=");
#else
        unsetenv("FILL_JOB_TEST_CRASH");
#endif
    }
#ifndef _WIN32
    {
        // Killing the program that started a job ends the job too. (On Windows the
        // job object sees to it.)
        const pid_t p = ::fork();
        if (p == 0)
        {
            ::execl(exe.c_str(), exe.c_str(), "--die", job.in.parent_path().c_str(), "job-1", (char*)nullptr);
            ::_exit(98);
        }
        int status = 0;
        ::waitpid(p, &status, 0);
        double f0 = 0.0, f1 = 0.0, x = 0.0;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const bool began = SimJob::ReadProgress(SimJob::ProgressPath(job.out), f0, x);
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        SimJob::ReadProgress(SimJob::ProgressPath(job.out), f1, x);
        Check(WIFSIGNALED(status) && began && f0 == f1 && f1 < 1.0 && !fs::exists(job.out), "runner, killed: its job ended with it, at " + std::to_string(f1));
        job.RemoveOutput();
    }
#endif
#ifdef __linux__   // (the test itself: Windows has the same limit)
    {
        // Far too little memory: the job says so, and nothing else suffers.
        LocalJobRunner poor(exe, (uint64_t)12 << 20);
        auto j = poor.Start(SimJob::Type::Fill3D, job, err);
        const SimJob::Status st = finish(*j);
        std::string said = st.detail;
        const bool refused = st.state == State::Failed || (ReadFillOutput(job.out, c.mesh, c.bc, c.setup, r, said) ? !r.ok : true);
        if (said.empty()) said = r.message;
        Check(refused, "runner, 12 MB of memory: " + said);
        job.RemoveOutput();
        LocalJobRunner rich(exe, (uint64_t)2 << 30);
        j = rich.Start(SimJob::Type::Fill3D, job, err);
        Check(finish(*j).state == State::Finished && ReadFillOutput(job.out, c.mesh, c.bc, c.setup, r, err) && r.ok, "runner, 2 GB of memory: finished " + err);
        job.RemoveOutput();
    }
#endif
    {
        LocalJobRunner nowhere(dir / "no-such-program.exe");
        err.clear();
        const bool none = nowhere.Start(SimJob::Type::Fill3D, job, err) == nullptr;
        Check(none && !err.empty(), "runner, no program: " + err);
    }
    job.RemoveAll();
    Check(fs::is_empty(job.in.parent_path()), "runner: no job files left behind");

    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
