#include <sys/types.h>
#include <zygisk.hpp>
#include <jni.h>
#include <android/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <string>

#include "log.h"
#include "payload.h"
#include "resolver_hook.h"
#include "egl_hook.h"
#include "loader.h"

using zygisk::Api;
using zygisk::AppSpecializeArgs;
using zygisk::ServerSpecializeArgs;

#define TARGET_PROCESS "com.dts.freefiremax"

class GlesWallhackModule : public zygisk::ModuleBase {
public:
    void onLoad(Api* api, JNIEnv* env) override {
        this->api = api;
        this->env = env;
        GLOGI("gles_wallhack: onLoad");
    }

    void preAppSpecialize(AppSpecializeArgs* args) override {
        // Nothing needed pre-specialize.
    }

    void postAppSpecialize(const AppSpecializeArgs* args) override {
        // 1. Check disabled flag in MODDIR
        const char* moddir = getenv("MODDIR");
        if (moddir) {
            std::string disabled_path = std::string(moddir) + "/disabled";
            if (access(disabled_path.c_str(), F_OK) == 0) {
                GLOGI("gles_wallhack: disabled flag found at %s, skipping", disabled_path.c_str());
                return;
            }
        }

        // 2. Verify process name matches exactly
        if (!args->nice_name) {
            GLOGW("gles_wallhack: nice_name is null, bailing");
            return;
        }
        const char* process = env->GetStringUTFChars(args->nice_name, nullptr);
        if (!process) {
            GLOGW("gles_wallhack: GetStringUTFChars failed, bailing");
            return;
        }
        const bool is_target = (strcmp(process, TARGET_PROCESS) == 0);
        if (!is_target) {
            GLOGD("gles_wallhack: process '%s' != target '%s', bailing", process, TARGET_PROCESS);
            env->ReleaseStringUTFChars(args->nice_name, process);
            return;
        }

#if defined(__aarch64__)
        constexpr int is_64_bit = 1;
#else
        constexpr int is_64_bit = 0;
#endif
        GLOGI("gles_wallhack: postAppSpecialize for %s (64-bit=%d)",
              process, is_64_bit);
        env->ReleaseStringUTFChars(args->nice_name, process);

        // 3. Initialize payload subsystem (loads config, signatures, resolves GL)
        if (moddir) {
            payload_init(moddir);
        } else {
            GLOGW("gles_wallhack: MODDIR not set, using default");
            payload_init("/data/adb/modules/gles_wallhack");
        }

        // 4. Install resolver hooks (dlsym, eglGetProcAddress) - primary technique
        resolver_hook_install();

        // 5. Install egl hooks (eglMakeCurrent, eglSwapBuffers) - render thread gating
        egl_hook_install();

        GLOGI("gles_wallhack: all hooks installed successfully");
    }

    void preServerSpecialize(ServerSpecializeArgs* args) override {
        // Not targeting system_server
    }

    void postServerSpecialize(const ServerSpecializeArgs* args) override {
        // Not targeting system_server
    }

private:
    Api* api = nullptr;
    JNIEnv* env = nullptr;
};

// Zygisk module entry points
REGISTER_ZYGISK_MODULE(GlesWallhackModule)
