#include "sig.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <utility>

#include "log.h"

namespace {

void trim(std::string& s) {
    size_t end = s.find_last_not_of(" \t\r\n");
    if (end == std::string::npos) { s.clear(); return; }
    s = s.substr(0, end + 1);
    size_t start = s.find_first_not_of(" \t");
    if (start != std::string::npos) s = s.substr(start);
}

bool split_kv(const std::string& line, std::string& key, std::string& val) {
    size_t eq = line.find('=');
    if (eq == std::string::npos) return false;
    key = line.substr(0, eq);
    val = line.substr(eq + 1);
    trim(key);
    trim(val);
    return !key.empty();
}

bool parse_hex64(const std::string& s, uint64_t& out) {
    if (s.empty() || s.size() > 16) return false;
    char* endptr = nullptr;
    uint64_t v = std::strtoull(s.c_str(), &endptr, 16);
    if (endptr == s.c_str() || *endptr != '\0') return false;
    out = v;
    return true;
}

bool has_any_field(const SigEntry& e) {
    return e.has_shader_hash || e.index_count >= 0 || e.stride >= 0;
}

std::vector<SigEntry> parse_signatures_stream(std::istream& in) {
    std::vector<SigEntry> out;
    SigEntry cur;
    bool in_block = false;

    auto flush_cur = [&]() {
        if (in_block && has_any_field(cur)) {
            out.push_back(cur);
        }
        cur = SigEntry{};
        in_block = false;
    };

    std::string line;
    while (std::getline(in, line)) {
        size_t hash_pos = line.find('#');
        if (hash_pos != std::string::npos) {
            line = line.substr(0, hash_pos);
        }
        trim(line);
        if (line.empty()) {
            flush_cur();
            continue;
        }

        std::istringstream tok(line);
        std::string token;
        int token_count = 0;
        std::vector<std::pair<std::string, std::string>> kvs;
        while (tok >> token) {
            std::string k, v;
            if (split_kv(token, k, v)) {
                kvs.emplace_back(std::move(k), std::move(v));
                token_count++;
            }
        }
        if (kvs.empty()) continue;

        // Multiple key=value tokens on one line -> treat the whole line as one entry.
        if (token_count > 1) {
            flush_cur();
            for (const auto& kv : kvs) {
                const auto& k = kv.first;
                const auto& v = kv.second;
                if (k == "shader_hash") {
                    cur.shader_hash = v;
                    cur.has_shader_hash = parse_hex64(v, cur.shader_hash_u64);
                } else if (k == "index_count") {
                    cur.index_count = std::atoi(v.c_str());
                } else if (k == "tolerance") {
                    cur.tolerance = std::atoi(v.c_str());
                } else if (k == "stride") {
                    cur.stride = std::atoi(v.c_str());
                } else if (k == "mode") {
                    if (v == "always") cur.mode = 1;
                    else if (v == "range") cur.mode = 0;
                } else if (k == "enabled") {
                    cur.enabled = std::atoi(v.c_str());
                }
            }
            in_block = true;
            flush_cur();
            continue;
        }

        // Single key=value per line -> accumulate into current block.
        const auto& k = kvs[0].first;
        const auto& v = kvs[0].second;
        if (k == "shader_hash" && in_block && cur.has_shader_hash) {
            flush_cur();
        }
        in_block = true;
        if (k == "shader_hash") {
            cur.shader_hash = v;
            cur.has_shader_hash = parse_hex64(v, cur.shader_hash_u64);
        } else if (k == "index_count") {
            cur.index_count = std::atoi(v.c_str());
        } else if (k == "tolerance") {
            cur.tolerance = std::atoi(v.c_str());
        } else if (k == "stride") {
            cur.stride = std::atoi(v.c_str());
        } else if (k == "mode") {
            if (v == "always") cur.mode = 1;
            else if (v == "range") cur.mode = 0;
        } else if (k == "enabled") {
            cur.enabled = std::atoi(v.c_str());
        }
    }
    flush_cur();
    return out;
}

} // namespace

uint64_t fnv1a_64(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

std::string u64_to_hex16(uint64_t v) {
    static const char* hex = "0123456789abcdef";
    char out[17];
    for (int i = 15; i >= 0; --i) {
        out[i] = hex[v & 0xF];
        v >>= 4;
    }
    out[16] = '\0';
    return std::string(out);
}

std::string fnv1a_16hex(const void* data, size_t len) {
    return u64_to_hex16(fnv1a_64(data, len));
}

std::vector<SigEntry> load_signatures(const char* path) {
    if (!path) return {};
    std::ifstream in(path);
    if (!in.is_open()) {
        GLOGW("signatures.txt not readable: %s", path);
        return {};
    }
    return parse_signatures_stream(in);
}

std::vector<SigEntry> load_signatures_from_fd(int fd) {
    if (fd < 0) return {};
    std::string content;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        content.append(buf, static_cast<size_t>(n));
    }
    std::istringstream in(content);
    return parse_signatures_stream(in);
}

bool sig_match_u64(const SigEntry& sig,
                   uint64_t shader_hash,
                   bool has_shader_hash,
                   int32_t index_count,
                   int32_t stride) {
    if (!sig.enabled) return false;

    if (sig.has_shader_hash) {
        if (!has_shader_hash || sig.shader_hash_u64 != shader_hash) return false;
    }

    if (sig.index_count >= 0) {
        if (index_count < 0) return false;
        const int32_t lo = sig.index_count - sig.tolerance;
        const int32_t hi = sig.index_count + sig.tolerance;
        if (index_count < lo || index_count > hi) return false;
    }

    if (sig.stride >= 0) {
        if (stride < 0 || sig.stride != stride) return false;
    }

    return true;
}

bool sig_match(const SigEntry& sig,
               const char* shader_hash,
               int32_t index_count,
               int32_t stride) {
    uint64_t h = 0;
    bool has_h = false;
    if (shader_hash && shader_hash[0] != '\0') {
        has_h = parse_hex64(shader_hash, h);
    }
    return sig_match_u64(sig, h, has_h, index_count, stride);
}
