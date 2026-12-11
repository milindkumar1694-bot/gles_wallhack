#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A single learned or configured draw signature. All populated fields must
// match; any subset may be populated. index_count matches as a band
// ± tolerance (default 32).
struct SigEntry {
    std::string shader_hash;      // FNV-1a over glShaderSource source, 16 hex chars
    uint64_t shader_hash_u64 = 0; // Parsed 64-bit hash for fast integer matching
    bool     has_shader_hash = false;
    int32_t  index_count = -1;    // -1 means "not populated / don't care"
    int32_t  tolerance = 32;
    int32_t  stride = -1;         // -1 means not populated
    int      mode = -1;           // 0=range, 1=always, -1=inherit config.txt
    int      enabled = 1;         // per-signature enable
};

// Parse signatures from a file path or an already-opened file descriptor.
// Supports both single-line ("shader_hash=... index_count=...") and multi-line
// key=value blocks separated by blank lines or repeated leading keys.
std::vector<SigEntry> load_signatures(const char* path);
std::vector<SigEntry> load_signatures_from_fd(int fd);

// Compute FNV-1a 64-bit hash over `data`.
uint64_t fnv1a_64(const void* data, size_t len);
std::string u64_to_hex16(uint64_t v);
std::string fnv1a_16hex(const void* data, size_t len);

// Fast integer-based signature matching.
bool sig_match_u64(const SigEntry& sig,
                   uint64_t shader_hash,
                   bool has_shader_hash,
                   int32_t index_count,
                   int32_t stride);

// Legacy string-based helper.
bool sig_match(const SigEntry& sig,
               const char* shader_hash,
               int32_t index_count,
               int32_t stride);
