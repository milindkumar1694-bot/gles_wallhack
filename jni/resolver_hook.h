#pragma once

namespace zygisk {
struct Api;
}

// Install PLT/GOT hooks via Zygisk Api during postAppSpecialize and scan
// loaded ELFs. Future dlopen/android_dlopen_ext calls automatically scan
// newly loaded libraries (e.g., libunity.so) via dl_iterate_phdr.
void resolver_hook_install(zygisk::Api* api);
