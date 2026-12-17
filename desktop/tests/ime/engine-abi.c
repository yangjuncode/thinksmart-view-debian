// SPDX-License-Identifier: GPL-3.0-or-later
// Calls the MSIME C ABI through dlopen to check symbols, ABI version and version string.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    uint32_t (*abi)(void) = (uint32_t (*)(void))dlsym(h, "msime_engine_abi_version");
    const char *(*ver)(void) = (const char *(*)(void))dlsym(h, "msime_engine_version");
    if (!abi || !ver) {
        fprintf(stderr, "missing abi_version or version\n");
        return 1;
    }
    uint32_t v = abi();
    if ((v >> 16) != 1 || (v & 0xffff) < 1) {
        fprintf(stderr, "unexpected ABI %u.%u\n", v >> 16, v & 0xffff);
        return 1;
    }
    const char *const names[] = {
        "msime_engine_last_error", "msime_engine_string_free", "msime_engine_prepare_runtime",
        "msime_engine_session_new", "msime_engine_session_free", "msime_engine_key_char",
        "msime_engine_state_get", "msime_engine_candidate_get", "msime_engine_select",
        "msime_engine_command", "msime_engine_reset_context",
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!dlsym(h, names[i])) {
            fprintf(stderr, "missing symbol %s\n", names[i]);
            return 1;
        }
    printf("version=%s\nabi=%u.%u\n", ver(), v >> 16, v & 0xffff);
    return 0;
}
