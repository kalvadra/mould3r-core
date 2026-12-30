#pragma once
// ===========================================================================
// LocalJobRunner — runs SimJob jobs on this PC, each in a worker process: the
// given executable launched as "<exe> <worker switch> <in> <out>" (see
// MeshWorker.h). Mould3r gives its own executable.
//
//  * Launched directly: no shell, no console window.
//  * Windows: the worker is put in a kill-on-close job object BEFORE it runs
//    its first instruction, so it can never outlive the program that launched
//    it; closing or crashing that program ends it too.
//  * Elsewhere: the worker holds one end of a pipe and ends as soon as the
//    program at the other end is gone, which comes to the same.
//  * An optional memory limit per worker (Windows and Linux): past it, the
//    worker's own allocations fail and it reports that, instead of taking the
//    PC down.
//  * Cancel ends the process at once (fTetWild has no cancel hook, and one
//    fill step on a large mesh can take a while).
//  * A job counts as Finished when the worker left an output file, whatever
//    its exit code; a worker that crashes leaves none.
//
// Standard C++ and the system's process calls only: no wx and no event loop,
// so it works from any thread and in a program with no window.
// ===========================================================================

#include <cstdint>
#include <filesystem>

#include "SimJob.h"

class LocalJobRunner : public SimJob::Runner
{
public:
    // Keep the runner for as long as its jobs: on Windows, destroying it ends them.
    explicit LocalJobRunner(std::filesystem::path executable, uint64_t maxMemoryBytes = 0);
    ~LocalJobRunner() override;
    LocalJobRunner(const LocalJobRunner&) = delete;
    LocalJobRunner& operator=(const LocalJobRunner&) = delete;

    std::string Name() const override { return "This PC"; }
    std::unique_ptr<SimJob::Job> Start(SimJob::Type type, const SimJob::Files& files, std::string& error) override;

private:
    std::filesystem::path m_exe;
    uint64_t m_maxMemory = 0;
    void* m_jobObject = nullptr;   // Windows: every worker belongs to it
};
