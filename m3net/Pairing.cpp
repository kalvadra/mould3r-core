// Pairing.cpp — see Pairing.h.
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include "Pairing.h"
#include "Protocol.h"

#include <algorithm>
#include <fstream>
#include <iterator>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using nlohmann::json;

namespace Pairing
{
    namespace
    {
        constexpr char kLetters[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";   // 32: five bits each
    }

    std::string NewCode()
    {
        unsigned char r[16];
        if (RAND_bytes(r, sizeof(r)) != 1) return {};
        std::string s;
        for (int i = 0; i < 16; ++i)
        {
            if (i && i % 4 == 0) s += '-';
            s += kLetters[r[i] & 31];
        }
        return s;
    }

    bool ReadCode(const std::string& typed, std::string& code)
    {
        code.clear();
        int n = 0;
        for (char c : typed)
        {
            if (c == ' ' || c == '-' || c == '\t' || c == '\r' || c == '\n') continue;
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            if (c == 'O') c = '0';
            if (c == 'I' || c == 'L') c = '1';
            if (std::string(kLetters).find(c) == std::string::npos || n == 16) return false;
            if (n && n % 4 == 0) code += '-';
            code += c;
            ++n;
        }
        return n == 16;
    }

    std::string Proof(const std::string& code, Side by, const std::string& serverFp, const std::string& appFp, const std::string& name)
    {
        // The fingerprints have a fixed length and the name comes last, so no two
        // different facts give the same text.
        const std::string text = std::string("mould3r pairing 1\n") + (by == Side::App ? "app\n" : "server\n") + serverFp + "\n" + appFp + "\n" + name;
        unsigned char mac[EVP_MAX_MD_SIZE];
        unsigned int n = 0;
        if (!HMAC(EVP_sha256(), code.data(), (int)code.size(), (const unsigned char*)text.data(), text.size(), mac, &n)) return {};
        std::string hex;
        for (unsigned int i = 0; i < n; ++i) { hex += "0123456789abcdef"[mac[i] >> 4]; hex += "0123456789abcdef"[mac[i] & 15]; }
        return hex;
    }

    bool Same(const std::string& a, const std::string& b)
    {
        return !a.empty() && a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
    }
}

// ---- PeerList ---------------------------------------------------------------
bool PeerList::Load(std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mu);
    m_peers.clear();
    std::error_code ec;
    if (!fs::exists(m_file, ec)) return true;
    std::string text;
    {
        std::ifstream f(m_file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    const json j = json::parse(text, nullptr, false);
    bool ok = j.is_object() && j.contains("paired") && j["paired"].is_array();
    std::vector<Peer> peers;
    if (ok) for (const json& e : j["paired"])
    {
        Peer p;
        auto str = [&](const char* key, std::string& to)
        {
            if (!e.is_object() || !e.contains(key) || !e[key].is_string()) ok = false;
            else to = e[key].get<std::string>();
        };
        str("fingerprint", p.fingerprint);
        str("name", p.name);
        str("address", p.address);
        if (!ok || !M3Net::IsHash(p.fingerprint) || !e.contains("pairedAt") || !e["pairedAt"].is_number_integer()) { ok = false; break; }
        p.pairedAt = e["pairedAt"].get<int64_t>();
        peers.push_back(std::move(p));
    }
    if (ok) { m_peers = std::move(peers); return true; }
    fs::rename(m_file, fs::path(m_file) += ".bad", ec);
    error = "The list of paired programs couldn't be read, so it starts empty. They have to be paired again.";
    return false;
}

std::vector<Peer> PeerList::All() const
{
    std::lock_guard<std::mutex> lock(m_mu);
    return m_peers;
}

std::optional<Peer> PeerList::Find(const std::string& fingerprint) const
{
    std::lock_guard<std::mutex> lock(m_mu);
    for (const Peer& p : m_peers) if (p.fingerprint == fingerprint) return p;
    return std::nullopt;
}

bool PeerList::Put(const Peer& p, std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mu);
    std::vector<Peer> v = m_peers;
    std::erase_if(v, [&](const Peer& x) { return x.fingerprint == p.fingerprint; });
    v.push_back(p);
    if (!Save(v, error)) return false;
    m_peers = std::move(v);
    return true;
}

bool PeerList::Remove(const std::string& fingerprint, std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mu);
    // Out of the list at once, even if the file can't be written.
    std::erase_if(m_peers, [&](const Peer& x) { return x.fingerprint == fingerprint; });
    return Save(m_peers, error);
}

bool PeerList::Save(const std::vector<Peer>& peers, std::string& error) const
{
    json list = json::array();
    for (const Peer& p : peers)
        list.push_back({ { "fingerprint", p.fingerprint }, { "name", p.name }, { "address", p.address }, { "pairedAt", p.pairedAt } });
    const std::string text = json{ { "paired", list } }.dump(2, ' ', false, json::error_handler_t::replace);
    std::error_code ec;
    fs::create_directories(m_file.parent_path(), ec);
    const fs::path part = fs::path(m_file) += ".part";
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f.write(text.data(), (std::streamsize)text.size());
        f.close();
        if (!f) { error = "The list of paired programs couldn't be saved."; return false; }
    }
    ec.clear();
    fs::rename(part, m_file, ec);
    if (ec) { error = "The list of paired programs couldn't be saved."; return false; }
    return true;
}
