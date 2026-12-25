// Protocol.cpp — see Protocol.h.
#include "Protocol.h"

#include <cmath>
#include <initializer_list>

#include <nlohmann/json.hpp>

using nlohmann::json;

namespace M3Net
{
    namespace
    {
        constexpr Stage kStages[] = { Stage::AwaitingInput, Stage::Queued, Stage::Running,
                                      Stage::Finished, Stage::Cancelled, Stage::Failed };

        // Text from outside may hold bytes that aren't UTF-8 (a system message,
        // a path): replace those rather than throw.
        std::string Dump(const json& j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); }

        // One message being read. Every Get names a field, so Done() can refuse
        // whatever is left over. The first problem sticks.
        class Fields
        {
        public:
            Fields(const std::string& text, std::string& error) : m_error(error)
            {
                m_error.clear();
                if (text.size() > kMaxMessageBytes) { m_error = "The message is too long."; return; }
                m_j = json::parse(text, nullptr, false);
                if (!m_j.is_object()) m_error = "The message isn't a JSON object.";
            }
            void Get(const char* key, std::string& v, size_t maxLength)
            {
                const json* x = Take(key, [](const json& j) { return j.is_string(); }, "text");
                if (!x) return;
                v = x->get<std::string>();
                if (v.size() > maxLength) Bad(key, "is too long");
            }
            void Get(const char* key, int64_t& v, int64_t lo, int64_t hi)
            {
                const json* x = Take(key, [](const json& j) { return j.is_number_integer(); }, "a whole number");
                if (!x) return;
                if (x->is_number_unsigned() && x->get<uint64_t>() > (uint64_t)hi) { Bad(key, "is out of range"); return; }
                v = x->get<int64_t>();
                if (v < lo || v > hi) Bad(key, "is out of range");
            }
            void Get(const char* key, double& v)
            {
                const json* x = Take(key, [](const json& j) { return j.is_number(); }, "a number");
                if (!x) return;
                v = x->get<double>();
                if (!std::isfinite(v)) Bad(key, "is out of range");
            }
            void Get(const char* key, std::vector<std::string>& v)
            {
                const json* x = Take(key, [](const json& j) { return j.is_array() && j.size() <= 100; }, "a list");
                if (!x) return;
                v.clear();
                for (const json& s : *x)
                {
                    if (!s.is_string()) { Bad(key, "must hold only text"); return; }
                    v.push_back(s.get<std::string>());
                }
            }
            void Bad(const char* key, const char* why)
            {
                if (m_error.empty()) m_error = std::string("\"") + key + "\" " + why + ".";
            }
            bool ok() const { return m_error.empty(); }
            bool Done()
            {
                if (m_error.empty() && m_taken != m_j.size()) m_error = "The message has a field this version doesn't know.";
                return m_error.empty();
            }

        private:
            template <class Test> const json* Take(const char* key, Test test, const char* what)
            {
                if (!m_error.empty()) return nullptr;
                const auto it = m_j.find(key);
                if (it == m_j.end()) { Bad(key, "is missing"); return nullptr; }
                ++m_taken;
                if (!test(*it)) { m_error = std::string("\"") + key + "\" must be " + what + "."; return nullptr; }
                return &*it;
            }
            json         m_j;
            size_t       m_taken = 0;
            std::string& m_error;
        };

        void GetType(Fields& f, SimJob::Type& t)
        {
            std::string name;
            f.Get("type", name, 100);
            if (f.ok() && !SimJob::FromName(name, t)) f.Bad("type", "isn't a job this version knows");
        }
        void GetProtocol(Fields& f)
        {
            int64_t p = 0;
            f.Get("protocol", p, 0, 1000000);
            if (f.ok() && p != kProtocol) f.Bad("protocol", "is a different version: update Mould3r and the server to match");
        }
        constexpr int64_t kMaxBytes = (int64_t)1 << 50;
    }

    bool IsHash(const std::string& s)
    {
        return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
    }

    std::string CleanName(const std::string& name)
    {
        std::string s;
        for (char c : name) if ((unsigned char)c >= 32 && c != 127) s += c;
        if (s.size() > kMaxName)
        {
            size_t n = kMaxName;
            while (n && ((unsigned char)s[n] & 0xC0) == 0x80) --n;   // not in the middle of a letter
            s.resize(n);
        }
        return s;
    }

    const char* Name(Stage s)
    {
        switch (s)
        {
        case Stage::AwaitingInput: return "awaiting-input";
        case Stage::Queued:        return "queued";
        case Stage::Running:       return "running";
        case Stage::Finished:      return "finished";
        case Stage::Cancelled:     return "cancelled";
        case Stage::Failed:        break;
        }
        return "failed";
    }

    std::string ToJson(const ServerInfo& v)
    {
        return Dump({ { "protocol", v.protocol }, { "name", v.name }, { "version", v.version }, { "jobs", v.jobs }, { "paired", v.paired } });
    }
    std::string ToJson(const PairMessage& v)
    {
        return Dump({ { "protocol", kProtocol }, { "name", v.name }, { "proof", v.proof } });
    }
    std::string ToJson(const JobRequest& v)
    {
        return Dump({ { "protocol", kProtocol }, { "type", SimJob::Info(v.type).name },
                      { "inputBytes", v.inputBytes }, { "inputSha256", v.inputSha256 } });
    }
    std::string ToJson(const JobStatus& v)
    {
        return Dump({ { "id", v.id }, { "type", SimJob::Info(v.type).name }, { "stage", Name(v.stage) },
                      { "ahead", v.ahead }, { "fraction", v.fraction }, { "simTimeS", v.simTimeS },
                      { "exitCode", v.exitCode }, { "detail", v.detail },
                      { "resultBytes", v.resultBytes }, { "resultSha256", v.resultSha256 } });
    }
    std::string ErrorJson(const std::string& message) { return Dump({ { "error", message } }); }

    bool FromJson(const std::string& text, ServerInfo& v, std::string& error)
    {
        // Not strict about the version or extra fields: this is how a client
        // finds out that the versions differ.
        v = ServerInfo{};
        const json j = text.size() > kMaxMessageBytes ? json() : json::parse(text, nullptr, false);
        if (!j.is_object() || !j.contains("protocol") || !j["protocol"].is_number_integer())
        {
            error = "That isn't a Mould3r server.";
            return false;
        }
        v.protocol = j["protocol"].get<int>();
        for (auto [key, to] : { std::pair{ "name", &v.name }, std::pair{ "version", &v.version } })
            if (j.contains(key) && j[key].is_string()) *to = CleanName(j[key].get<std::string>());
        if (j.contains("jobs") && j["jobs"].is_array())
            for (const json& s : j["jobs"]) if (s.is_string()) v.jobs.push_back(s.get<std::string>());
        if (j.contains("paired") && j["paired"].is_boolean()) v.paired = j["paired"].get<bool>();
        return true;
    }

    bool FromJson(const std::string& text, PairMessage& v, std::string& error)
    {
        v = PairMessage{};
        Fields f(text, error);
        GetProtocol(f);
        f.Get("name", v.name, kMaxName);
        f.Get("proof", v.proof, 64);
        if (f.ok() && (v.name.empty() || CleanName(v.name) != v.name)) f.Bad("name", "isn't one that can be shown");
        if (f.ok() && !IsHash(v.proof)) f.Bad("proof", "isn't an HMAC-SHA-256");
        return f.Done();
    }

    bool FromJson(const std::string& text, JobRequest& v, std::string& error)
    {
        v = JobRequest{};
        Fields f(text, error);
        GetProtocol(f);
        GetType(f, v.type);
        int64_t bytes = 0;
        f.Get("inputBytes", bytes, 1, kMaxBytes);
        v.inputBytes = (uint64_t)bytes;
        f.Get("inputSha256", v.inputSha256, 64);
        if (f.ok() && !IsHash(v.inputSha256)) f.Bad("inputSha256", "isn't a SHA-256");
        return f.Done();
    }

    bool FromJson(const std::string& text, JobStatus& v, std::string& error)
    {
        v = JobStatus{};
        Fields f(text, error);
        std::string stage;
        int64_t ahead = 0, exitCode = 0, bytes = 0;
        f.Get("id", v.id, 64);
        GetType(f, v.type);
        f.Get("stage", stage, 32);
        f.Get("ahead", ahead, 0, 1000000);
        f.Get("fraction", v.fraction);
        f.Get("simTimeS", v.simTimeS);
        f.Get("exitCode", exitCode, INT32_MIN, INT32_MAX);
        f.Get("detail", v.detail, 8192);
        f.Get("resultBytes", bytes, 0, kMaxBytes);
        f.Get("resultSha256", v.resultSha256, 64);
        v.ahead = (int)ahead;
        v.exitCode = (int)exitCode;
        v.resultBytes = (uint64_t)bytes;
        bool known = false;
        for (Stage s : kStages) if (stage == Name(s)) { v.stage = s; known = true; }
        if (f.ok() && !known) f.Bad("stage", "isn't one this version knows");
        if (f.ok() && v.stage == Stage::Finished && !IsHash(v.resultSha256)) f.Bad("resultSha256", "isn't a SHA-256");
        return f.Done();
    }

    std::string ErrorFromJson(const std::string& text)
    {
        const json j = text.size() > kMaxMessageBytes ? json() : json::parse(text, nullptr, false);
        return j.is_object() && j.contains("error") && j["error"].is_string() ? j["error"].get<std::string>() : std::string();
    }
}
