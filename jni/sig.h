#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A single learned or configured draw signature. All populated fields must
// match; any subset may be populated. index_count matches as a band
// ± tolerance (default 32).
struct SigEntry {
    std::string shader_hash;   // FNV-1a over glShaderSource source, 16 hex chars
    int32_t  index_count = -1; // -1 means "not populated / don't care"
    int32_t  tolerance = 32;
    int32_t  stride = -1;      // -1 means not populated
    int      mode = 0;         // 0=range (default), 1=always; -1 = not populated
    int      enabled = 1;      // per-signature enable
};

// Parse signatures.txt. Returns the list of enabled+disabled entries
// (caller filters on enabled). Lines starting with '#' are blank/ignored.
// Malformed lines are skipped with a log warning.
std::vector<SigEntry> load_signatures(const char* path);

// Compute FNV-1a 64-bit hash over `data`, return as lowercase hex string
// truncated to 16 characters.
std::string fnv1a_16hex(const void* data, size_t len);

// Test whether a draw matches a signature. `shader_hash` may be empty (not
// populated -> skip). `index_count` compared as band ± tolerance when both
// populated. `stride` compared exactly when populated. `mode`/`enabled` are
// informational (matching does not consider them).
bool sig_match(const SigEntry& sig,
               const char* shader_hash,   // may be nullptr
               int32_t index_count,       // -1 if unknown
               int32_t stride);           // -1 if unknown
