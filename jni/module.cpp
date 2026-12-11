#include <sys/types.h>
#include <zygisk.hpp>
#include <jni.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "payload.h"
#include "resolver_hook.h"
#include "sig.h"

using zygisk::Api;
using zygisk::AppSpecializeArgs;
using zygisk::ServerSpecializeArgs;

#define TARGET_PROCESS "com.dts.freefiremax"
#define DEFAULT_MODDIR "/data/adb/modules/gles_wallhack"

namespace {

std::string jstring_to_std(JNIEnv* env, jstring s) {
    if (!env || !s) return {};
    const char* utf = env->GetStringUTFChars(s, nullptr);
    if (!utf) return {};
    std::string out(utf);
    env->ReleaseStringUTFChars(s, utf);
    return out;
}

bool exists_in_moddir(int mod_fd, const char* rel_path, const char* fallback_dir) {
    if (mod_fd >= 0) {
        int fd = openat(mod_fd, rel_path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            close(fd);
            return true;
        }
    }
    std::string full = std::string(fallback_dir) + "/" + rel_path;
    return access(full.c_str(), F_OK) == 0;
}

std::string read_fd_all(int fd) {
    std::string out;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

} // namespace

class GlesWallhackModule : public zygisk::ModuleBase {
public:
    void onLoad(Api* api, JNIEnv* env) override {
        this->api = api;
        this->env = env;
    }

    void preAppSpecialize(AppSpecializeArgs* args) override {
        if (!args || !args->nice_name) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        const std::string process = jstring_to_std(env, args->nice_name);
        if (process != TARGET_PROCESS) {
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        is_target_ = true;
        app_data_dir_ = jstring_to_std(env, args->app_data_dir);

        const char* env_moddir = getenv("MODDIR");
        moddir_ = (env_moddir && env_moddir[0] != '\0') ? env_moddir : DEFAULT_MODDIR;

        int mod_fd = api->getModuleDir();
        if (exists_in_moddir(mod_fd, "disabled", moddir_.c_str())) {
            if (mod_fd >= 0) close(mod_fd);
            GLOGI("gles_wallhack: disabled flag found, unloading module");
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        // Parse config.txt via Zygisk module dir fd (or fallback path).
        if (mod_fd >= 0) {
            int cfg_fd = openat(mod_fd, "config.txt", O_RDONLY | O_CLOEXEC);
            if (cfg_fd >= 0) {
                config_ = payload_parse_config_str(read_fd_all(cfg_fd));
                close(cfg_fd);
            } else {
                config_ = payload_load_config_file((moddir_ + "/config.txt").c_str());
            }

            int sig_fd = openat(mod_fd, "signatures.txt", O_RDONLY | O_CLOEXEC);
            if (sig_fd >= 0) {
                sigs_ = load_signatures_from_fd(sig_fd);
                close(sig_fd);
            } else {
                sigs_ = load_signatures((moddir_ + "/signatures.txt").c_str());
            }
            close(mod_fd);
        } else {
            config_ = payload_load_config_file((moddir_ + "/config.txt").c_str());
            sigs_ = load_signatures((moddir_ + "/signatures.txt").c_str());
        }

        if (config_.enabled == 0) {
            GLOGI("gles_wallhack: enabled=0 in config.txt, unloading module");
            api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
            return;
        }

        is_active_ = true;
    }

    void postAppSpecialize(const AppSpecializeArgs* /*args*/) override {
        if (!is_target_ || !is_active_) return;

#if defined(__aarch64__)
        constexpr int is_64_bit = 1;
#else
        constexpr int is_64_bit = 0;
#endif
        GLOGI("gles_wallhack: initializing for %s (64-bit=%d, sigs=%zu)",
              TARGET_PROCESS, is_64_bit, sigs_.size());

        payload_init_with(config_, std::move(sigs_), moddir_, app_data_dir_);
        resolver_hook_install(api);
    }

    void preServerSpecialize(ServerSpecializeArgs* /*args*/) override {
        api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }

    void postServerSpecialize(const ServerSpecializeArgs* /*args*/) override {}

private:
    Api* api = nullptr;
    JNIEnv* env = nullptr;
    bool is_target_ = false;
    bool is_active_ = false;
    std::string moddir_;
    std::string app_data_dir_;
    PayloadConfig config_{};
    std::vector<SigEntry> sigs_;
};

REGISTER_ZYGISK_MODULE(GlesWallhackModule)
