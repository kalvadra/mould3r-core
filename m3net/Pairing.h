#pragma once
// ===========================================================================
// Pairing — how an app and a server come to know each other, and the list each
// keeps of the ones it knows.
//
// The server shows a one-time code; its owner types it into the app. Both then
// prove to the other that they know the code WITHOUT sending it: each sends an
// HMAC, keyed with the code, over the two certificates it sees on this very
// connection. Someone in between would have to show certificates of their own,
// and the proofs would not match. The code has 80 random bits, so it can't be
// found by trying, neither live (a few attempts end it) nor from a recorded proof.
//
// Afterwards the certificates' fingerprints are enough (Identity.h).
//
// No wx.
// ===========================================================================

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Pairing
{
    inline constexpr int kCodeSeconds = 300;   // how long a code can be used
    inline constexpr int kMaxAttempts = 5;     // wrong ones before it is withdrawn

    // "7K3M-Q9TD-X2VB-84HN": digits and letters without I, L, O and U. Empty if
    // the system has no random numbers to give.
    std::string NewCode();
    // What was typed, as NewCode writes it: any case, spaces and dashes; O is 0,
    // I and L are 1. False if it can't be a code.
    bool ReadCode(const std::string& typed, std::string& code);

    enum class Side { App, Server };
    // `name`: what the side making the proof calls itself.
    std::string Proof(const std::string& code, Side by, const std::string& serverFingerprint,
                      const std::string& appFingerprint, const std::string& name);
    bool Same(const std::string& a, const std::string& b);   // takes equally long whatever differs
}

// An app or a server this program is paired with.
struct Peer
{
    std::string fingerprint;     // who it is
    std::string name;            // what it called itself
    std::string address;         // servers: host:port
    int64_t     pairedAt = 0;    // seconds since 1970
};

// The list, kept in a JSON file. Safe from any thread.
class PeerList
{
public:
    explicit PeerList(std::filesystem::path file) : m_file(std::move(file)) {}

    // A missing file is an empty list. One that can't be read is set aside, and
    // the list is empty: false with the reason.
    bool Load(std::string& error);
    std::vector<Peer>   All() const;
    std::optional<Peer> Find(const std::string& fingerprint) const;
    bool Put(const Peer& p, std::string& error);                    // replaces the one with its fingerprint
    bool Remove(const std::string& fingerprint, std::string& error);

private:
    bool Save(const std::vector<Peer>& peers, std::string& error) const;   // m_mu held
    std::filesystem::path m_file;
    mutable std::mutex    m_mu;
    std::vector<Peer>     m_peers;
};
