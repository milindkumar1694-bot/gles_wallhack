#pragma once

#include <android/log.h>
#include <cstdint>
#include <cstdio>
#include <string>

// Log verbosity is gated by the DEBUG preprocessor define. debug=0 in
// config.txt keeps logcat quiet — a chatty logcat is a timing signal.
// Define DEBUG=1 at compile time for development builds.
#ifdef DEBUG
#define GLOGD(...) __android_log_print(ANDROID_LOG_DEBUG, "GLESWH", __VA_ARGS__)
#define GLOGI(...) __android_log_print(ANDROID_LOG_INFO, "GLESWH", __VA_ARGS__)
#else
#define GLOGD(...) ((void)0)
#define GLOGI(...) ((void)0)
#endif
#define GLOGW(...) __android_log_print(ANDROID_LOG_WARN, "GLESWH", __VA_ARGS__)
#define GLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "GLESWH", __VA_ARGS__)

// Buffered, rotating file logger. Writes to MODDIR/log/run.log and rotates
// at 1 MB. All public methods are safe to call from any thread (internal
// mutex protects the shared buffer and file handle).
class GLog {
public:
    // Construct with the module directory. The log path becomes
    // <moddir>/log/run.log. The directory is created if missing.
    explicit GLog(const std::string& moddir = "");

    ~GLog();

    // Append a printf-style message. Thread-safe.
    void vprintf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    // Convenience: write a single line.
    void line(const char* msg);

    // Flush the buffer to disk. Thread-safe.
    void flush();

    // Set the module directory at runtime (called before first log).
    void set_moddir(const std::string& moddir);

    static GLog& instance();

private:
    std::string moddir_;
    std::string logpath_;
    FILE* file_{nullptr};
    char buffer_[4096];
    size_t buf_len_{0};

    void ensure_dir();
    void ensure_file();
    void rotate_if_needed();
    void write_locked(const char* data, size_t len);
};
