#pragma once
// Sha256 — FIPS 180-4, for checking that a file arrived as it was sent.
// Standard C++ only.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

class Sha256
{
public:
    void        Add(const void* data, size_t bytes);
    std::string Hex();   // lower case; call once, at the end

    // Of a whole file; empty if it can't be read.
    static std::string OfFile(const std::filesystem::path& path);

private:
    void Block(const uint8_t* p);
    uint32_t m_h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint8_t  m_buf[64] = {};
    uint64_t m_bytes = 0;
};
