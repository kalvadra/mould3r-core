// Identity.cpp — see Identity.h.
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <wincrypt.h>   // before OpenSSL, which clears the names both use
#  ifdef _MSC_VER
#    pragma comment(lib, "crypt32.lib")
#  endif
#endif
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include "Identity.h"
#include "Sha256.h"

#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

namespace
{
    template <class T, void (*Free)(T*)> struct Freer { void operator()(T* p) const { Free(p); } };
    using Key  = std::unique_ptr<EVP_PKEY, Freer<EVP_PKEY, EVP_PKEY_free>>;
    using Cert = std::unique_ptr<X509, Freer<X509, X509_free>>;
    struct BioFree { void operator()(BIO* b) const { BIO_free(b); } };
    using Bio = std::unique_ptr<BIO, BioFree>;

    std::string Text(BIO* b)
    {
        char* p = nullptr;
        const long n = BIO_get_mem_data(b, &p);
        return n > 0 ? std::string(p, (size_t)n) : std::string();
    }

    // Encrypted for this Windows user; as it is elsewhere.
    bool Protect(const std::string& in, std::string& out)
    {
#ifdef _WIN32
        DATA_BLOB a{ (DWORD)in.size(), (BYTE*)in.data() }, b{};
        if (!::CryptProtectData(&a, L"Mould3r network identity", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &b)) return false;
        out.assign((const char*)b.pbData, b.cbData);
        ::LocalFree(b.pbData);
#else
        out = in;
#endif
        return true;
    }
    bool Unprotect(const std::string& in, std::string& out)
    {
#ifdef _WIN32
        DATA_BLOB a{ (DWORD)in.size(), (BYTE*)in.data() }, b{};
        if (!::CryptUnprotectData(&a, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &b)) return false;
        out.assign((const char*)b.pbData, b.cbData);
        ::SecureZeroMemory(b.pbData, b.cbData);
        ::LocalFree(b.pbData);
#else
        out = in;
#endif
        return true;
    }

    bool Read(const fs::path& p, std::string& s)
    {
        std::ifstream f(p, std::ios::binary);
        s.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        return (bool)f || f.eof();
    }
}

std::shared_ptr<Identity> Identity::Parse(const std::string& pem)
{
    const Bio b(BIO_new_mem_buf(pem.data(), (int)pem.size()));
    if (!b) return nullptr;
    const Key key(PEM_read_bio_PrivateKey(b.get(), nullptr, nullptr, nullptr));
    const Cert cert(PEM_read_bio_X509(b.get(), nullptr, nullptr, nullptr));
    if (!key || !cert || X509_check_private_key(cert.get(), key.get()) != 1) return nullptr;

    std::shared_ptr<Identity> id(new Identity);
    const Bio k(BIO_new(BIO_s_mem())), c(BIO_new(BIO_s_mem()));
    unsigned char* der = nullptr;
    const int n = i2d_X509(cert.get(), &der);
    if (n <= 0) return nullptr;
    Sha256 h;
    h.Add(der, (size_t)n);
    OPENSSL_free(der);
    if (!k || !c || PEM_write_bio_PrivateKey(k.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
        PEM_write_bio_X509(c.get(), cert.get()) != 1) return nullptr;
    id->m_fingerprint = h.Hex();
    id->m_key = Text(k.get());
    id->m_cert = Text(c.get());
    return id;
}

std::shared_ptr<Identity> Identity::Make()
{
    const Key key(EVP_EC_gen("P-256"));
    const Cert cert(X509_new());
    unsigned char serial[16];
    if (!key || !cert || RAND_bytes(serial, sizeof(serial)) != 1) return nullptr;
    serial[0] = (unsigned char)((serial[0] & 0x7f) | 0x40);   // positive, and never shorter
    BIGNUM* bn = BN_bin2bn(serial, sizeof(serial), nullptr);
    X509* x = cert.get();
    // The dates mean nothing here (the fingerprint is what counts), so they are
    // wide enough that a PC with a wrong clock can still connect.
    X509_NAME* name = X509_get_subject_name(x);
    const bool ok = bn && BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x)) && X509_set_version(x, 2) == 1 &&
        ASN1_TIME_set_string(X509_getm_notBefore(x), "20200101000000Z") == 1 &&
        ASN1_TIME_set_string(X509_getm_notAfter(x), "99991231235959Z") == 1 &&
        X509_set_pubkey(x, key.get()) == 1 &&
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)"Mould3r", -1, -1, 0) == 1 &&
        X509_set_issuer_name(x, name) == 1 && X509_sign(x, key.get(), EVP_sha256()) > 0;
    BN_free(bn);
    if (!ok) return nullptr;
    const Bio b(BIO_new(BIO_s_mem()));
    if (!b || PEM_write_bio_PrivateKey(b.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
        PEM_write_bio_X509(b.get(), x) != 1) return nullptr;
    return Parse(Text(b.get()));
}

std::shared_ptr<const Identity> Identity::Load(const fs::path& file, std::string& note, std::string& error)
{
    note.clear();
    std::error_code ec;
    if (fs::exists(file, ec))
    {
        std::string stored, pem;
        if (!Read(file, stored)) { error = "This PC's network identity can't be opened: " + file.filename().string(); return nullptr; }
        if (Unprotect(stored, pem)) if (auto id = Parse(pem)) return id;
        fs::rename(file, fs::path(file) += ".bad", ec);
        note = "The saved network identity couldn't be read, so a new one was made. Everything paired before has to be paired again.";
    }
    const std::shared_ptr<Identity> id = Make();
    std::string stored;
    if (!id || !Protect(id->m_key + id->m_cert, stored)) { error = "A network identity for this PC couldn't be made."; return nullptr; }

    fs::create_directories(file.parent_path(), ec);
    const fs::path part = fs::path(file) += ".part";
    fs::remove(part, ec);
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
#ifndef _WIN32
        fs::permissions(part, fs::perms::owner_read | fs::perms::owner_write, ec);   // before the key is in it
#endif
        f.write(stored.data(), (std::streamsize)stored.size());
        f.close();
        if (!f) ec = std::make_error_code(std::errc::io_error);
    }
    if (!ec) fs::rename(part, file, ec);
    if (ec) { fs::remove(part, ec); error = "This PC's network identity couldn't be saved."; return nullptr; }
    return id;
}
