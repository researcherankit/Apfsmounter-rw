#pragma once
// apfs_util.h — checksum, CRC-32c, time conversion
// Must be included AFTER windows.h
#include <windows.h>
#include <cstdint>
#include <cstring>
#include "apfs_types.h"

// ── Fletcher-64 (APFS on-disk checksum) ──────────────────────────────────────
// Zeros the first 8 bytes, then computes over the whole block.
inline void apfs_set_checksum(void* blk, uint32_t sz) {
    const uint64_t MOD = 0xFFFFFFFFull;
    uint32_t* w = reinterpret_cast<uint32_t*>(blk);
    w[0] = 0; w[1] = 0;
    uint64_t s1 = 0, s2 = 0;
    for (uint32_t i = 0, n = sz / 4; i < n; i++) {
        s1 = (s1 + w[i]) % MOD;
        s2 = (s2 + s1)   % MOD;
    }
    w[0] = static_cast<uint32_t>((MOD - (s1 + s2)       % MOD) % MOD);
    w[1] = static_cast<uint32_t>((MOD - (s1 + 2ull * s2) % MOD) % MOD);
}

// ── CRC-32c byte (Castagnoli) — no unary minus on unsigned ───────────────────
inline uint32_t crc32c_byte(uint32_t crc, uint8_t b) {
    crc ^= static_cast<uint32_t>(b);
    for (int i = 0; i < 8; i++) {
        uint32_t mask = (crc & 1u) ? 0x82F63B78u : 0u;
        crc = (crc >> 1) ^ mask;
    }
    return crc;
}

// APFS name hash: CRC-32c of name (no NUL), upper 22 bits
inline uint32_t apfs_hash_name(const char* name, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) crc = crc32c_byte(crc, static_cast<uint8_t>(name[i]));
    crc ^= 0xFFFFFFFFu;
    return (crc >> 10) & 0x3FFFFFu;
}

// ── Time: APFS (ns since 2001-01-01) <-> Windows FILETIME (100ns since 1601-01-01)
static const uint64_t APFS_EPOCH_HNS = 12622780800ull * 10000000ull;

inline uint64_t apfs_to_filetime(uint64_t ns)  { return (ns / 100ull) + APFS_EPOCH_HNS; }
inline uint64_t filetime_to_apfs(uint64_t hns) {
    return (hns > APFS_EPOCH_HNS) ? (hns - APFS_EPOCH_HNS) * 100ull : 0ull;
}
inline uint64_t apfs_now() {
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    return filetime_to_apfs(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}
