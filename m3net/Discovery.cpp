// Discovery.cpp — see Discovery.h.
#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0A00
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <iphlpapi.h>
#  ifdef _MSC_VER
#    pragma comment(lib, "ws2_32.lib")
#    pragma comment(lib, "iphlpapi.lib")
#  endif
#else
#  include <arpa/inet.h>
#  include <ifaddrs.h>
#  include <net/if.h>
#  include <netinet/in.h>
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include "Discovery.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <random>
#include <set>
#include <sstream>

#include <nlohmann/json.hpp>

using nlohmann::json;

namespace M3Net
{
    namespace
    {
        using Steady = std::chrono::steady_clock;

        // A question is padded to this size, and no answer is longer than the
        // question: nobody can use a server to multiply traffic at someone else.
        constexpr size_t kQuestionBytes = 512;
        constexpr size_t kMaxFound = 64;

#ifdef _WIN32
        using Socket = SOCKET;
        const Socket kNone = INVALID_SOCKET;
        void Close(Socket s) { ::closesocket(s); }
        struct Winsock { Winsock() { WSADATA d; ::WSAStartup(MAKEWORD(2, 2), &d); } };
        void Ready() { static Winsock once; }
#else
        using Socket = int;
        const Socket kNone = -1;
        void Close(Socket s) { ::close(s); }
        void Ready() {}
#endif

        sockaddr_in At(uint32_t address, int port)   // address: network order
        {
            sockaddr_in a;
            std::memset(&a, 0, sizeof(a));
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = address;
            a.sin_port = htons((uint16_t)port);
            return a;
        }
        uint32_t Parse(const std::string& s)
        {
            in_addr a;
            return ::inet_pton(AF_INET, s.c_str(), &a) == 1 ? (uint32_t)a.s_addr : 0;
        }
        std::string Text(uint32_t address)
        {
            in_addr a;
            a.s_addr = address;
            char b[INET_ADDRSTRLEN] = "";
            ::inet_ntop(AF_INET, &a, b, sizeof(b));
            return b;
        }
        // One packet; false if none came in time (or it couldn't be read).
        bool Receive(Socket s, int milliseconds, std::string& text, sockaddr_in& from)
        {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(s, &set);
            timeval t;
            t.tv_sec = milliseconds / 1000;
            t.tv_usec = (milliseconds % 1000) * 1000;
            if (::select((int)s + 1, &set, nullptr, nullptr, &t) <= 0) return false;
            char b[2048];
            socklen_t n = sizeof(from);
            const auto got = ::recvfrom(s, b, (int)sizeof(b), 0, (sockaddr*)&from, &n);
            if (got <= 0 || from.sin_family != AF_INET) return false;
            text.assign(b, (size_t)got);
            return true;
        }
        void Send(Socket s, const std::string& text, const sockaddr_in& to)
        {
            (void)::sendto(s, text.data(), (int)text.size(), 0, (const sockaddr*)&to, (int)sizeof(to));
        }
        std::string Field(const json& j, const char* key)
        {
            return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
        }
        json Message(const std::string& text, const char* kind)   // null if it isn't one
        {
            json j = json::parse(text, nullptr, false);
            return j.is_object() && Field(j, "mould3r") == kind ? j : json();
        }
    }

    std::vector<Nic> Nics()
    {
        Ready();
        std::vector<Nic> out;
        auto add = [&](uint32_t address, int prefix)
        {
            const uint32_t a = ntohl(address);
            if (!a || (a >> 24) == 127 || (a >> 16) == 0xA9FE) return;   // 169.254: no network after all
            const uint32_t host = prefix >= 32 ? 0u : 0xFFFFFFFFu >> prefix;
            out.push_back({ Text(address), prefix < 31 ? Text(htonl(a | host)) : std::string() });
        };
#ifdef _WIN32
        ULONG size = 16384;
        std::vector<unsigned char> buf;
        ULONG r = ERROR_BUFFER_OVERFLOW;
        for (int i = 0; i < 4 && r == ERROR_BUFFER_OVERFLOW; ++i)
        {
            buf.resize(size);
            r = ::GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS,
                                       nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
        }
        if (r != NO_ERROR) return out;
        for (const bool router : { true, false })
        for (const auto* n = (const IP_ADAPTER_ADDRESSES*)buf.data(); n; n = n->Next)
        {
            if (router != (n->FirstGatewayAddress != nullptr)) continue;
            if (n->OperStatus != IfOperStatusUp || n->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (const auto* u = n->FirstUnicastAddress; u; u = u->Next)
                if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET)
                    add((uint32_t)((const sockaddr_in*)u->Address.lpSockaddr)->sin_addr.s_addr, (int)u->OnLinkPrefixLength);
        }
#else
        // The networks with a router, as the kernel lists them (Linux): a line whose
        // destination is 0. Elsewhere there is no such file, and no order.
        std::set<std::string> routed;
        std::ifstream routes("/proc/net/route");
        for (std::string line; std::getline(routes, line);)
        {
            std::istringstream words(line);
            std::string name, destination;
            if (words >> name >> destination && destination == "00000000") routed.insert(name);
        }
        ifaddrs* all = nullptr;
        if (::getifaddrs(&all) != 0) return out;
        for (const bool router : { true, false })
        for (const ifaddrs* n = all; n; n = n->ifa_next)
        {
            if (router != (n->ifa_name && routed.count(n->ifa_name))) continue;
            if (!n->ifa_addr || !n->ifa_netmask || n->ifa_addr->sa_family != AF_INET) continue;
            if (!(n->ifa_flags & IFF_UP) || (n->ifa_flags & IFF_LOOPBACK)) continue;
            uint32_t mask = ntohl(((const sockaddr_in*)n->ifa_netmask)->sin_addr.s_addr);
            int prefix = 0;
            for (; mask & 0x80000000u; mask <<= 1) ++prefix;
            add(((const sockaddr_in*)n->ifa_addr)->sin_addr.s_addr, prefix);
        }
        ::freeifaddrs(all);
#endif
        return out;
    }

    std::vector<FoundServer> FindServers(int milliseconds, int port)
    {
        Ready();
        const std::vector<Nic> nics = Nics();
        std::random_device random;
        std::string id;
        for (int i = 0; i < 16; ++i) id += "0123456789abcdef"[random() & 15];
        std::string question = json{ { "mould3r", "find" }, { "id", id } }.dump();
        question.resize(kQuestionBytes, ' ');

        // One socket per network, so that each question goes out on its own one;
        // and one for a server on this PC.
        struct Way { Socket s; uint32_t to; };
        std::vector<Way> ways;
        auto open = [&](uint32_t from, uint32_t to)
        {
            const Socket s = ::socket(AF_INET, SOCK_DGRAM, 0);
            if (s == kNone) return;
            const int yes = 1;
            const sockaddr_in a = At(from, 0);
            if (::setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof(yes)) != 0 ||
                ::bind(s, (const sockaddr*)&a, sizeof(a)) != 0) { Close(s); return; }
            ways.push_back({ s, to });
        };
        open(htonl(INADDR_LOOPBACK), htonl(INADDR_LOOPBACK));
        for (const Nic& n : nics) if (!n.broadcast.empty() && ways.size() < 16) open(Parse(n.address), Parse(n.broadcast));

        std::vector<FoundServer> found;
        const auto start = Steady::now();
        auto ms = [&] { return (int)std::chrono::duration_cast<std::chrono::milliseconds>(Steady::now() - start).count(); };
        int asked = 0;
        while (!ways.empty() && ms() < milliseconds)
        {
            // Twice, as a packet can get lost.
            if (asked < 2 && ms() >= asked * milliseconds / 3)
            {
                ++asked;
                for (const Way& w : ways) Send(w.s, question, At(w.to, port));
            }
            for (const Way& w : ways)
            {
                std::string text;
                sockaddr_in from;
                if (!Receive(w.s, std::max(1, 40 / (int)ways.size()), text, from) || text.size() > kQuestionBytes) continue;
                const json j = Message(text, "server");
                if (j.is_null() || Field(j, "id") != id) continue;
                FoundServer f;
                f.name = CleanName(Field(j, "name"));
                f.fingerprint = Field(j, "fingerprint");
                if (j.contains("port") && j["port"].is_number_integer()) f.port = (int)std::clamp<int64_t>(j["port"].get<int64_t>(), 0, 65536);
                if (f.name.empty() || !IsHash(f.fingerprint) || f.port < 1 || f.port > 65535) continue;
                f.host = Text((uint32_t)from.sin_addr.s_addr);
                f.thisPC = f.host.rfind("127.", 0) == 0 || std::any_of(nics.begin(), nics.end(), [&](const Nic& n) { return n.address == f.host; });
                if (f.thisPC) f.host = "127.0.0.1";
                const auto same = std::find_if(found.begin(), found.end(), [&](const FoundServer& x) { return x.fingerprint == f.fingerprint; });
                if (same == found.end()) { if (found.size() < kMaxFound) found.push_back(std::move(f)); }
                else if (f.thisPC && !same->thisPC) *same = std::move(f);
            }
        }
        for (const Way& w : ways) Close(w.s);
        std::sort(found.begin(), found.end(), [](const FoundServer& a, const FoundServer& b) { return a.name != b.name ? a.name < b.name : a.fingerprint < b.fingerprint; });
        return found;
    }

    bool ReadAddress(const std::string& typed, std::string& host, int& port)
    {
        const size_t a = typed.find_first_not_of(" \t\r\n"), b = typed.find_last_not_of(" \t\r\n");
        host = a == std::string::npos ? std::string() : typed.substr(a, b - a + 1);
        port = kDefaultPort;
        const size_t colon = host.find(':');
        if (colon != std::string::npos)
        {
            const std::string p = host.substr(colon + 1);
            host.resize(colon);
            if (p.empty() || p.size() > 5 || p.find_first_not_of("0123456789") != std::string::npos) return false;
            port = std::stoi(p);
        }
        if (host.empty() || host.size() > 253 || port < 1 || port > 65535) return false;
        for (char c : host)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) return false;
        // Only digits and dots: then it has to be a whole address.
        if (host.find_first_not_of("0123456789.") == std::string::npos) return Parse(host) != 0;
        return host.front() != '.' && host.front() != '-';
    }

    std::unique_ptr<Announcer> Announcer::Start(const std::string& name, int serverPort, const std::string& fingerprint, std::string& error, int port)
    {
        Ready();
        const Socket s = ::socket(AF_INET, SOCK_DGRAM, 0);
        const sockaddr_in a = At(htonl(INADDR_ANY), port);
#ifdef _WIN32
        const int yes = 1;
        if (s != kNone) ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&yes, sizeof(yes));
#endif
        if (s == kNone || ::bind(s, (const sockaddr*)&a, sizeof(a)) != 0)
        {
            if (s != kNone) Close(s);
            error = "UDP port " + std::to_string(port) + " is in use on this PC";
            return nullptr;
        }
        std::unique_ptr<Announcer> x(new Announcer);
        x->m_name = name;
        x->m_serverPort = serverPort;
        x->m_fingerprint = fingerprint;
        x->m_socket = (intptr_t)s;
        x->m_thread = std::thread([p = x.get()] { p->Run(); });
        return x;
    }

    Announcer::~Announcer()
    {
        m_stop = true;
        if (m_thread.joinable()) m_thread.join();
        if (m_socket != -1) Close((Socket)m_socket);
    }

    void Announcer::Run()
    {
        const Socket s = (Socket)m_socket;
        while (!m_stop)
        {
            std::string text;
            sockaddr_in from;
            const auto t = Steady::now();
            if (!Receive(s, 200, text, from))
            {
                // Windows reports here that an earlier answer didn't arrive. That is
                // fine, but don't spin if it goes on.
                if (Steady::now() - t < std::chrono::milliseconds(5)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (text.size() != kQuestionBytes) continue;
            const json j = Message(text, "find");
            const std::string id = j.is_null() ? std::string() : Field(j, "id");
            if (id.size() != 16 || id.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
            const std::string answer = json{ { "mould3r", "server" }, { "id", id }, { "name", m_name }, { "port", m_serverPort },
                                             { "fingerprint", m_fingerprint } }.dump(-1, ' ', false, json::error_handler_t::replace);
            if (answer.size() <= text.size()) Send(s, answer, from);
        }
    }
}
