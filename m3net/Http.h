#pragma once
// ===========================================================================
// Http — cpp-httplib with encryption, set up the one way we use it. For the
// .cpp files of m3net (and its tests) only, and included FIRST: it sets up the
// Windows headers.
//
// TLS 1.3, with a certificate from both sides. Certificate authorities, host
// names and dates play no part: each side looks at the fingerprint of the
// certificate it is shown and decides for itself (Identity.h, Pairing.h).
// ===========================================================================
#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0A00
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif
#ifndef CPPHTTPLIB_OPENSSL_SUPPORT
#  define CPPHTTPLIB_OPENSSL_SUPPORT
#endif
#include "../third_party/httplib/httplib.h"

#include <memory>
#include <string>

#include "Identity.h"
#include "Sha256.h"

namespace M3Net
{
    // Who is at the other end; empty if it showed no certificate. TLS has already
    // checked that it holds the certificate's private key.
    inline std::string PeerFingerprint(httplib::tls::const_session_t session)
    {
        if (!session) return {};
        X509* cert = SSL_get1_peer_certificate(static_cast<const SSL*>(session));
        if (!cert) return {};
        unsigned char* der = nullptr;
        const int n = i2d_X509(cert, &der);
        X509_free(cert);
        if (n <= 0) return {};
        Sha256 h;
        h.Add(der, (size_t)n);
        OPENSSL_free(der);
        return h.Hex();
    }

    // A connection to a server. `seen` holds the fingerprint it must show; if
    // empty, the first one it shows is put there and must stay the same.
    inline std::unique_ptr<httplib::SSLClient> Connect(const Identity& me, const std::string& host, int port, std::shared_ptr<std::string> seen)
    {
        httplib::SSLClient::PemMemory pem{};
        pem.cert_pem = me.Certificate().data();
        pem.cert_pem_len = me.Certificate().size();
        pem.key_pem = me.PrivateKey().data();
        pem.key_pem_len = me.PrivateKey().size();
        auto c = std::make_unique<httplib::SSLClient>(host, port, pem);
        // Not the check against certificate authorities, but ours, which sees every
        // new connection before anything is sent on it.
        c->enable_server_certificate_verification(false);
        c->set_session_verifier([seen](httplib::tls::session_t s)
        {
            const std::string fp = PeerFingerprint(s);
            if (seen->empty()) *seen = fp;
            return !fp.empty() && fp == *seen ? httplib::SSLVerifierResponse::CertificateAccepted
                                              : httplib::SSLVerifierResponse::CertificateRejected;
        });
        if (c->tls_context()) SSL_CTX_set_min_proto_version(static_cast<SSL_CTX*>(c->tls_context()), TLS1_3_VERSION);
        c->set_follow_location(false);
        return c;
    }

    // A server that asks for a certificate and takes any: what each may do is
    // decided per request, from PeerFingerprint.
    inline std::unique_ptr<httplib::SSLServer> MakeServer(const Identity& me)
    {
        auto s = std::make_unique<httplib::SSLServer>([&me](httplib::tls::ctx_t ctx)
        {
            if (!httplib::tls::set_server_cert_pem(ctx, me.Certificate().c_str(), me.PrivateKey().c_str(), nullptr)) return false;
            SSL_CTX* c = static_cast<SSL_CTX*>(ctx);
            SSL_CTX_set_verify(c, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, [](int, X509_STORE_CTX*) { return 1; });
            // Every connection shows its certificate afresh.
            SSL_CTX_set_session_cache_mode(c, SSL_SESS_CACHE_OFF);
            SSL_CTX_set_options(c, SSL_OP_NO_TICKET);
            SSL_CTX_set_num_tickets(c, 0);
            return SSL_CTX_set_min_proto_version(c, TLS1_3_VERSION) == 1;
        });
        return s->is_valid() ? std::move(s) : nullptr;
    }
}
