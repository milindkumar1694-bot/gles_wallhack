#include "log.h"

#include <cstdarg>
#include <cstring>
#include <ctime>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::mutex g_log_mutex;
constexpr size_t kRotateSize = 1024 * 1024; // 1 MB

} // namespace

GLog::GLog(const std::string& moddir) : moddir_(moddir) {
    if (!moddir_.empty()) {
        logpath_ = moddir_ + "/log/run.log";
    }
    ensure_dir();
    ensure_file();
}

GLog::~GLog() {
    flush();
    if (file_) {
        fclose(file_);
        file_ = nullptr;
    }
}

void GLog::set_moddir(const std::string& moddir) {
    std::lock_guard<std::mutex> lk(g_log_mutex);
    if (moddir == moddir_) return;
    flush();
    if (file_) {
        fclose(file_);
        file_ = nullptr;
    }
    moddir_ = moddir;
    logpath_ = moddir.empty() ? std::string() : moddir + "/log/run.log";
    ensure_dir();
    ensure_file();
}

void GLog::ensure_dir() {
    if (moddir_.empty()) return;
    std::string logdir = moddir_ + "/log";
    // mkdir -p equivalent: create parents as needed.
    std::string path;
    size_t start = 0;
    while (start < logdir.size()) {
        size_t slash = logdir.find('/', start);
        if (slash == std::string::npos) slash = logdir.size();
        path = logdir.substr(0, slash);
        if (!path.empty()) mkdir(path.c_str(), 0755);
        start = slash + 1;
    }
}

void GLog::ensure_file() {
    if (logpath_.empty()) return;
    file_ = fopen(logpath_.c_str(), "a+");
    if (!file_) {
        // Degraded: file logging unavailable, logcat still works.
        return;
    }
}

void GLog::rotate_if_needed() {
    if (!file_) return;
    // fstat to check current size
    struct stat st;
    if (fstat(fileno(file_), &st) != 0) return;
    if (st.st_size < (off_t)kRotateSize) return;

    fclose(file_);
    file_ = nullptr;

    // Rotate: run.log.1 -> run.log.2 (not kept), run.log -> run.log.1
    std::string b1 = logpath_ + ".1";
    std::string b2 = logpath_ + ".2";
    unlink(b2.c_str());
    rename(b1.c_str(), b2.c_str());
    rename(logpath_.c_str(), b1.c_str());

    ensure_file();
}

void GLog::write_locked(const char* data, size_t len) {
    rotate_if_needed();
    if (!file_) return;
    size_t written = fwrite(data, 1, len, file_);
    (void)written;
    // Keep buffer in sync with file; flush periodically is handled by flush().
    if (buf_len_ + len < sizeof(buffer_)) {
        memcpy(buffer_ + buf_len_, data, len);
        buf_len_ += len;
    }
}

void GLog::vprintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[2048];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;

    std::lock_guard<std::mutex> lk(g_log_mutex);
    // Also emit to logcat (always, cheap).
    __android_log_print(ANDROID_LOG_INFO, "GLESWH", "%.*s", (int)len, tmp);
    write_locked(tmp, len);
}

void GLog::line(const char* msg) {
    vprintf("%s\n", msg);
}

void GLog::flush() {
    std::lock_guard<std::mutex> lk(g_log_mutex);
    if (!file_) return;
    fflush(file_);
    buf_len_ = 0;
}

GLog& GLog::instance() {
    static GLog g_log;
    return g_log;
}
