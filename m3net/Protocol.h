#pragma once
// ===========================================================================
// Protocol — the messages between Mould3r and a server, as docs/protocol.md
// describes them. Both sides build and read them HERE, so they can't drift.
//
// Reading is strict: a message with a field missing, of the wrong type, out of
// range or not known is refused, with a reason fit to send back.
// ===========================================================================

#include <cstdint>
#include <string>
#include <vector>

#include "SimJob.h"

namespace M3Net
{
    inline constexpr int         kProtocol = 2;
    inline constexpr int         kDefaultPort = 42710;
    inline constexpr const char* kProtocolHeader = "X-Mould3r-Protocol";
    inline constexpr size_t      kMaxMessageBytes = 64 * 1024;   // a JSON message; files are apart

    struct ServerInfo
    {
        int         protocol = 0;
        std::string name;                 // what its owner called it
        std::string version;              // of the server program
        std::vector<std::string> jobs;    // the job types it runs
        bool        paired = false;       // with whoever is asking
    };

    // Pairing: each side proves that it knows the code (Pairing.h). Both messages
    // are the same: the app's in the request, the server's in the answer.
    struct PairMessage
    {
        std::string name;                 // what this side calls itself
        std::string proof;
    };

    struct JobRequest
    {
        SimJob::Type type = SimJob::Type::MeshTet;
        uint64_t     inputBytes = 0;
        std::string  inputSha256;
    };

    // A job as the server sees it.
    enum class Stage { AwaitingInput, Queued, Running, Finished, Cancelled, Failed };
    const char* Name(Stage s);
    inline bool Ended(Stage s) { return s == Stage::Finished || s == Stage::Cancelled || s == Stage::Failed; }

    struct JobStatus
    {
        std::string  id;
        SimJob::Type type = SimJob::Type::MeshTet;
        Stage        stage = Stage::AwaitingInput;
        int          ahead = 0;           // Queued: how many jobs run first
        double       fraction = -1.0;     // as SimJob::Status
        double       simTimeS = 0.0;
        int          exitCode = 0;
        std::string  detail;              // Failed / Cancelled: why
        uint64_t     resultBytes = 0;     // Finished
        std::string  resultSha256;
    };

    std::string ToJson(const ServerInfo& v);
    std::string ToJson(const PairMessage& v);
    std::string ToJson(const JobRequest& v);
    std::string ToJson(const JobStatus& v);
    std::string ErrorJson(const std::string& message);

    bool FromJson(const std::string& text, ServerInfo& v, std::string& error);
    bool FromJson(const std::string& text, PairMessage& v, std::string& error);
    bool FromJson(const std::string& text, JobRequest& v, std::string& error);
    bool FromJson(const std::string& text, JobStatus& v, std::string& error);
    std::string ErrorFromJson(const std::string& text);   // empty if it isn't one

    bool IsHash(const std::string& s);                    // 64 lower-case hex digits
    // A name as it may be shown: no control characters, at most kMaxName bytes.
    inline constexpr size_t kMaxName = 100;
    std::string CleanName(const std::string& name);
}
