#pragma once
// ===========================================================================
// Discovery — finding compute servers on the local network.
//
// The app sends a small UDP packet to everyone on each network this PC is on;
// servers that accept other PCs answer it with their name, port and
// fingerprint. It works within one network: a server elsewhere (another
// subnet, a VPN) is reached by typing its address.
//
// An answer is a hint and nothing more: anyone on the network can send one.
// Who a server really is shows when connecting to it (Pairing.h).
//
// All functions are safe from any thread. No wx.
// ===========================================================================

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "Protocol.h"

namespace M3Net
{
    // Always this UDP port, whatever TCP port a server uses.
    inline constexpr int kDiscoveryPort = kDefaultPort;

    // This PC's own IPv4 addresses on networks that are up. Those with a router
    // come first: the others are often only for virtual machines or containers.
    struct Nic
    {
        std::string address, broadcast;   // broadcast: empty if the network has none
    };
    std::vector<Nic> Nics();

    struct FoundServer
    {
        std::string name, host, fingerprint;
        int         port = 0;
        bool        thisPC = false;       // then host is 127.0.0.1
    };
    // Ask, and collect answers for `milliseconds`. Sorted by name; each server once.
    std::vector<FoundServer> FindServers(int milliseconds = 700, int port = kDiscoveryPort);

    // "192.168.1.20", "workshop-pc:42711": a host name or IPv4 address, with the
    // default port if it names none. False if it can't be one.
    bool ReadAddress(const std::string& typed, std::string& host, int& port);

    // The server's side: answers while it exists.
    class Announcer
    {
    public:
        // Null with `error` if the port can't be had.
        static std::unique_ptr<Announcer> Start(const std::string& name, int serverPort, const std::string& fingerprint,
                                                std::string& error, int port = kDiscoveryPort);
        ~Announcer();
        Announcer(const Announcer&) = delete;
        Announcer& operator=(const Announcer&) = delete;

    private:
        Announcer() = default;
        void Run();
        std::string       m_name, m_fingerprint;
        int               m_serverPort = 0;
        intptr_t          m_socket = -1;
        std::atomic<bool> m_stop{ false };
        std::thread       m_thread;
    };
}
