#pragma once
// ===========================================================================
// Identity — who this program is on the network: a private key and a
// certificate made from it, created once and kept on this PC.
//
// The other side remembers the certificate's fingerprint when the two are
// paired (Pairing.h) and accepts nothing else afterwards. No authority vouches
// for it, and nothing in the certificate says whose it is.
//
// The key never leaves the PC. On Windows the file is encrypted for this
// Windows user (DPAPI); elsewhere only the user may read it.
//
// No wx.
// ===========================================================================

#include <filesystem>
#include <memory>
#include <string>

class Identity
{
public:
    // Read the one in `file`, or make it if there is none. One that can't be read
    // is set aside and replaced; `note` then says so, as everything paired with
    // the old one has to pair again. Null with `error` if none could be made.
    static std::shared_ptr<const Identity> Load(const std::filesystem::path& file, std::string& note, std::string& error);

    const std::string& Fingerprint() const { return m_fingerprint; }   // SHA-256 of the certificate, 64 hex digits
    const std::string& Certificate() const { return m_cert; }          // PEM
    const std::string& PrivateKey() const { return m_key; }            // PEM

private:
    Identity() = default;
    static std::shared_ptr<Identity> Make();
    static std::shared_ptr<Identity> Parse(const std::string& pem);
    std::string m_cert, m_key, m_fingerprint;
};
