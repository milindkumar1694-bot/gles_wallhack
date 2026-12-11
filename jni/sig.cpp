#include "sig.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "log.h"

namespace {

// Strip trailing whitespace / CR / LF.
void trim(std::string& s) {
    size_t end = s.find_last_not_of(" \t\r\n");
    if (end == std::string::npos) { s.clear(); return; }
    s = s.substr(0, end + 1);
    size_t start = s.find_first_not_of(" \t");
    if (start != std::string::npos) s = s.substr(start);
}

// Split "key=value" into key and trimmed value. Returns false if no '='.
bool split_kv(const std::string& line, std::string& key, std::string& val) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) return false;
    key = line.substr(0, eq);
    val = line.substr(eq + 1);
    trim(key);
    trim(val);
    return !key.empty();
}

uint64_t fnv1a_64(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

std::string to_hex16(uint64_t v) {
    static const char* hex = "0123456789abcdef";
    char out[17];
    for (int i = 15; i >= 0; --i) {
        out[i] = hex[v & 0xF];
        v >>= 4;
    }
    out[16] = '\0';
    return std::string(out);
}

} // namespace

std::string fnv1a_16hex(const void* data, size_t len) {
    return to_hex16(fnv1a_64(data, len));
}

std::vector<SigEntry> load_signatures(const char* path) {
    std::vector<SigEntry> out;
    if (!path) return out;

    std::ifstream in(path);
    if (!in.is_open()) {
        GLOGW("signatures.txt not readable: %s", path);
        return out;
    }

    std::string line;
    while (std::getline(in, line)) {
        trim(line);
        if (line.empty() || line[0] == '#') continue;

        SigEntry e;
        std::string rest = line;
        // Parse space-separated key=value tokens
        std::istringstream tok(rest);
        std::string token;
        while (tok >> token) {
            std::string k, v;
            if (!split_kv(token, k, v)) continue;
            if (k == "shader_hash") {
                e.shader_hash = v;
            } else if (k == "index_count") {
                e.index_count = std::atoi(v.c_str());
            } else if (k == "tolerance") {
                e.tolerance = std::atoi(v.c_str());
            } else if (k == "stride") {
                e.stride = std::atoi(v.c_str());
            } else if (k == "mode") {
                if (v == "always") e.mode = 1;
                else if (v == "range") e.mode = 0;
            } else if (k == "enabled") {
                e.enabled = std::atoi(v.c_str());
            }
        }
        out.push_back(e);
    }
    return out;
}

bool sig_match(const SigEntry& sig,
               const char* shader_hash,
               int32_t index_count,
               int32_t stride) {
    if (!sig.enabled) return false;

    if (!sig.shader_hash.empty()) {
        if (!shader_hash) return false;
        if (sig.shader_hash != shader_hash) return false;
    }

    if (sig.index_count >= 0) {
        if (index_count < 0) return false;
        int32_t lo = sig.index_count - sig.tolerance;
        int32_t hi = sig.index_count + sig.tolerance;
        if (index_count < lo || index_count > hi) return false;
    }

    if (sig.stride >= 0) {
        if (stride < 0) return false;
        if (sig.stride != stride) return false;
    }

    return true;
}
