// MeshWorker.cpp — see MeshWorker.h. No wx in this file: the worker runs
// before (and instead of) any UI.
#include "MeshWorker.h"
#include "Fill3DJob.h"
#include "SimJob.h"
#include "TetMeshJob.h"

#include <chrono>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <system_error>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <crtdbg.h>
#  include <cstdlib>
#else
#  include <cerrno>
#  include <cstdio>
#  include <cstdlib>
#  include <thread>
#  include <sys/resource.h>
#  include <unistd.h>
#endif

#ifdef M3_HAVE_TETMESH
#  include "m3tetmesh.h"
#endif

namespace
{
#ifdef _WIN32
    // Last resort for anything that escapes: end the process with the
    // exception code (the app reports it) instead of a system crash dialog.
    LONG WINAPI ExitOnUnhandledException(EXCEPTION_POINTERS* info)
    {
        const DWORD code = (info && info->ExceptionRecord) ? info->ExceptionRecord->ExceptionCode : 0xE0000001u;
        TerminateProcess(GetCurrentProcess(), code);
        return EXCEPTION_EXECUTE_HANDLER;
    }

    void SilenceCrashDialogs()
    {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        SetUnhandledExceptionFilter(ExitOnUnhandledException);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);   // abort(): no dialog, no WER report
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);             // debug CRT: assert/error to the
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG);              // debugger, not a message box
    }
#else
    // What LocalJobRunner asked for. Started by hand, there is nothing to do.
    void ObeyRunner()
    {
        if (const char* text = std::getenv(WorkerEnv::kLifeline))
        {
            const int fd = std::atoi(text);
            ::unsetenv(WorkerEnv::kLifeline);
            if (fd > 2)
                std::thread([fd]
                {
                    char c;
                    ssize_t n;
                    do n = ::read(fd, &c, 1); while (n > 0 || (n < 0 && errno == EINTR));
                    ::_exit(1);   // the runner is gone, and with it everyone who wanted the result
                }).detach();
        }
        if (const char* text = std::getenv(WorkerEnv::kMemory))
        {
            // RLIMIT_DATA counts what a program can really write to, as Windows'
            // limit does. (RLIMIT_AS would also count the address space each
            // thread sets aside and never uses.)
            const unsigned long long most = std::strtoull(text, nullptr, 10);
            ::unsetenv(WorkerEnv::kMemory);
            rlimit limit = {};
            if (most > 0 && ::getrlimit(RLIMIT_DATA, &limit) == 0 && (limit.rlim_max == RLIM_INFINITY || most < limit.rlim_max))
            {
                limit.rlim_cur = limit.rlim_max = (rlim_t)most;
                ::setrlimit(RLIMIT_DATA, &limit);
            }
        }
#  ifdef __linux__
        // If the whole PC runs out all the same, the system should end this
        // process and not the program that started it.
        if (std::FILE* f = std::fopen("/proc/self/oom_score_adj", "w"))
        {
            std::fputs("500", f);
            std::fclose(f);
        }
#  endif
    }
#endif

#ifdef M3_HAVE_TETMESH
#  ifdef _WIN32
    // m3tetmesh.dll is delay-loaded. Load it explicitly from the executable's
    // own folder first, so a missing / broken / wrong-version DLL becomes a
    // clean error message instead of a delay-load exception on first call.
    // (The delay-load stubs then bind to this already-loaded module.)
    bool LoadMesherDll(std::string& error)
    {
        wchar_t exe[4096];
        const DWORD n = GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
        if (n == 0 || n >= sizeof(exe) / sizeof(exe[0]))
        {
            error = "Could not locate this program's folder to find the 3D mesher.";
            return false;
        }
        const std::filesystem::path dll = std::filesystem::path(exe).parent_path() / L"m3tetmesh.dll";
        HMODULE h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!h)
        {
            const DWORD e = GetLastError();
            error = (e == ERROR_MOD_NOT_FOUND)
                ? "The 3D mesher (m3tetmesh.dll) is missing from the program's folder."
                : "The 3D mesher (m3tetmesh.dll) could not be loaded (Windows error " + std::to_string(e) + ").";
            return false;
        }
        using AbiFn = int32_t (*)();
        const auto abi = reinterpret_cast<AbiFn>(reinterpret_cast<void*>(GetProcAddress(h, "m3tet_abi_version")));
        if (!abi || abi() != M3TET_ABI_VERSION)
        {
            error = "m3tetmesh.dll is from a different version - rebuild it "
                    "(third_party/m3tetmesh/build_windows.bat).";
            return false;
        }
        return true;
    }
#  endif

    void RunMesher(const TetMesh::Surface& s, const TetMesh::Params& p, TetMesh::JobResult& r)
    {
#  ifdef _WIN32
        std::string error;
        if (!LoadMesherDll(error))
        {
            r.status = TetMesh::StatusMesherMissing;
            r.message = error;
            return;
        }
#  else
        if (m3tet_abi_version() != M3TET_ABI_VERSION)
        {
            r.status = TetMesh::StatusMesherMissing;
            r.message = "libm3tetmesh.so is from a different version - rebuild it (third_party/m3tetmesh/build_linux.sh).";
            return;
        }
#  endif
        M3TetParams mp;
        m3tet_default_params(&mp);
        mp.edgeLength = p.edgeLength;
        mp.epsilon = p.epsilon;
        mp.stopEnergy = p.stopEnergy;
        mp.maxPasses = p.maxPasses;
        mp.maxThreads = p.maxThreads;
        mp.coarsen = p.coarsen;
        mp.logLevel = 6;   // quiet: nobody reads the worker's console

        M3TetResult res;
        std::memset(&res, 0, sizeof(res));
        const auto t0 = std::chrono::steady_clock::now();
        const int32_t rc = m3tet_mesh(s.verts.data(), (int32_t)s.VertexCount(), s.tris.data(),
                                      (int32_t)s.TriangleCount(), &mp, &res);
        r.workerSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        r.status = rc;
        r.message = res.message;
        if (rc == M3TET_OK)
        {
            r.mesh.verts.assign(res.verts, res.verts + 3 * (size_t)res.nVerts);
            r.mesh.tets.assign(res.tets, res.tets + 4 * (size_t)res.nTets);
        }
        m3tet_free(&res);
    }
#endif
} // namespace

int RunMeshWorker(const std::filesystem::path& inPath, const std::filesystem::path& outPath)
{
#ifdef _WIN32
    SilenceCrashDialogs();
#else
    ObeyRunner();
#endif
    TetMesh::JobResult r;
    TetMesh::Surface s;
    TetMesh::Params p;
    std::string error;

    // fTetWild always writes a debug copy of the surface it tracked to
    // "__tracked_surface.stl" in the current working directory (m3tetmesh
    // leaves its output_path empty, and there is no option to turn it off).
    // The worker inherits Mould3r's working directory: the install folder,
    // or the source tree under the VS debugger. Work in the job's temp folder
    // instead (%LOCALAPPDATA%\Mould3r\mesh) and delete the file afterwards.
    // This changes only this worker process, never the main app.
    std::error_code ec;
    const std::filesystem::path jobDir = outPath.parent_path();
    const bool inJobDir = !jobDir.empty() &&
        (std::filesystem::current_path(jobDir, ec), !ec);

    if (!TetMesh::ReadJobInput(inPath, s, p, error))
    {
        r.status = TetMesh::StatusBadJobFile;
        r.message = error;
    }
    else
    {
#ifdef M3_HAVE_TETMESH
        RunMesher(s, p, r);
#else
        r.status = TetMesh::StatusMesherMissing;
        r.message = "This build doesn't include the 3D mesher: run "
#ifdef _WIN32
                    "third_party/m3tetmesh/build_windows.bat, then rebuild.";
#else
                    "third_party/m3tetmesh/build_linux.sh, then rebuild.";
#endif
#endif
    }

    // Only delete from the job folder we moved into, never from anywhere else.
    if (inJobDir) std::filesystem::remove(jobDir / "__tracked_surface.stl", ec);

    if (!TetMesh::WriteJobOutput(outPath, r, error))
        return TetMesh::StatusBadJobFile;
    return r.status;
}

int RunFillWorker(const std::filesystem::path& inPath, const std::filesystem::path& outPath)
{
#ifdef _WIN32
    SilenceCrashDialogs();
#else
    ObeyRunner();
#endif
    TetMesh::Mesh mesh;
    Flow3D::Boundary boundary;
    Flow3D::FillSetup setup;
    Flow3D::FillResult r;
    std::string error;
    bool readOk = false;
    try
    {
        readOk = Flow3D::ReadFillInput(inPath, mesh, boundary, setup, error);
        if (readOk)
        {
            SimJob::ProgressWriter progress(SimJob::ProgressPath(outPath));
            setup.progress = [&progress](double fraction, double simTimeS)
            {
                progress.Update(fraction, simTimeS);
                return true;   // Cancel ends this process, so there is nothing to ask here
            };
            r = Flow3D::RunIsothermalFill(mesh, TetMesh::TetFaceNeighbours(mesh), boundary, setup);
        }
        else
            r.message = error;
    }
    catch (const std::bad_alloc&)
    {
        r = Flow3D::FillResult{};
        r.message = "The solver ran out of memory. Try a coarser mesh.";
    }
    catch (const std::exception& e)
    {
        r = Flow3D::FillResult{};
        r.message = std::string("The solver stopped: ") + e.what();
    }
    catch (...)
    {
        r = Flow3D::FillResult{};
        r.message = "The solver stopped unexpectedly.";
    }

    if (!Flow3D::WriteFillOutput(outPath, r, error) || !readOk)
        return TetMesh::StatusBadJobFile;
    return 0;
}

bool HasMesher()
{
#if defined(M3_HAVE_TETMESH) && defined(_WIN32)
    wchar_t exe[4096];
    const DWORD n = GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    std::error_code ec;
    return n > 0 && n < sizeof(exe) / sizeof(exe[0]) &&
           std::filesystem::exists(std::filesystem::path(exe).parent_path() / L"m3tetmesh.dll", ec);
#elif defined(M3_HAVE_TETMESH)
    return true;
#else
    return false;
#endif
}
