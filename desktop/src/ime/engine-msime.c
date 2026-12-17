// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include "../../ime/msime_engine.h"
#include "layout.h"
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#define API(X) X(abi_version) X(prepare_runtime) X(string_free) X(session_new) X(session_free) \
    X(key_char) X(state_get) X(candidate_get) X(select) X(command) X(reset_context) X(set_int) \
    X(flush_learning)
struct engine {
    void *handle;
    msime_engine_session *session;
#define MEMBER(name) __typeof__(&msime_engine_##name) name;
    API(MEMBER)
};

static bool private_dir(const char *path)
{
    struct stat st;
    return g_mkdir_with_parents(path, 0700) == 0 && !lstat(path, &st) && S_ISDIR(st.st_mode) &&
           st.st_uid == geteuid() && !(st.st_mode & 0077);
}

static bool safe_path(const char *s)
{
    if (!s || *s != '/' || !g_utf8_validate(s, -1, NULL))
        return false;
    for (; *s; s++)
        if ((unsigned char)*s < 32 || *s == '"' || *s == '\\')
            return false;
    return true;
}

typedef struct engine engine;
G_DEFINE_AUTOPTR_CLEANUP_FUNC(engine, engine_close)

struct engine *engine_open(const char *library, const char *resources, const char *user, const char *cache)
{
    if (!safe_path(library) || !safe_path(resources) || !safe_path(user) || !safe_path(cache))
        return NULL;
    g_autoptr(engine) e = g_new0(engine, 1);
    e->handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    if (!e->handle)
        return NULL;
#define BIND(name) if (!(e->name = dlsym(e->handle, "msime_engine_" #name))) return NULL;
    API(BIND)
    uint32_t abi = e->abi_version();
    if ((abi >> 16) != MSIME_ENGINE_ABI_MAJOR || (abi & 65535) < MSIME_ENGINE_ABI_MINOR ||
        !private_dir(user) || !private_dir(cache))
        return NULL;
    const char *files[] = {"msime-pinyin.db", "msime-english.db", "msime-bigram.bin", "msime-trigram.bin"};
    for (size_t i = 0; i < G_N_ELEMENTS(files); i++) {
        g_autofree char *path = g_build_filename(resources, files[i], NULL);
        if (access(path, R_OK))
            return NULL;
    }
    msime_engine_paths paths = {.struct_size = sizeof paths, .resources = {resources, strlen(resources)},
        .user_data = {user, strlen(user)}, .cache = {cache, strlen(cache)}};
    const char id[] = "dict-v2_0_41";
    char *dir = NULL;
    if (e->prepare_runtime(&paths, id, sizeof id - 1, &dir)) {
        if (dir)
            e->string_free(dir);
        return NULL;
    }
    if (!dir)
        return NULL;
    if (!safe_path(dir)) {
        e->string_free(dir);
        return NULL;
    }
    g_autofree char *json = g_strdup_printf("{\"version\":1,\"scheme\":\"quanpin\",\"learning\":false,"
        "\"personal_context\":false,\"enabled_schemes\":[\"quanpin\"],\"paths\":{\"resources\":\"%s\","
        "\"user_data\":\"%s\",\"cache\":\"%s\",\"dictionaries\":\"%s\"}}", resources, user, cache, dir);
    e->string_free(dir);
    if (e->session_new(json, strlen(json), &e->session))
        return NULL;
    return g_steal_pointer(&e);
}

void engine_run(struct engine *e, struct result *out)
{
    struct request req = out->request;
    msime_engine_result r = {.struct_size = sizeof r};
    msime_engine_state state = {.struct_size = sizeof state};
    int rc = 0;
    out->failed = true;
    if (!e)
        return;
    switch (req.action) {
    case LOAD:
        rc = e->set_int(e->session, MSIME_ENGINE_OPTION_DEDICATED_ENGLISH, req.value == IME_LANG_EN);
        break;
    case RESET:
        rc = e->command(e->session, MSIME_ENGINE_COMMAND_CANCEL, &r);
        if (!rc)
            rc = e->reset_context(e->session);
        break;
    case TYPE: rc = e->key_char(e->session, req.value, 0, &r); break;
    case ERASE: rc = e->command(e->session, MSIME_ENGINE_COMMAND_BACKSPACE, &r); break;
    case SELECT: rc = e->select(e->session, req.revision, req.value, &r); break;
    }
    out->stale = rc == MSIME_ENGINE_STALE;
    if (rc && !out->stale)
        return;
    if (!rc && r.has_commit && req.action != RESET)
        out->commit = g_strndup(r.commit.ptr, r.commit.len);
    if (e->state_get(e->session, &state))
        return;
    out->revision = state.revision;
    out->state_flags = state.flags;
    out->preedit = g_strndup(state.preedit.ptr, state.preedit.len);
    for (unsigned i = 0; i < state.candidate_count && i < G_N_ELEMENTS(out->words); i++) {
        msime_engine_candidate c = {.struct_size = sizeof c};
        if (e->candidate_get(e->session, state.revision, i, &c))
            return;
        out->words[out->count++] = g_strndup(c.word.ptr, c.word.len);
    }
    out->failed = false;
}

void engine_close(struct engine *e)
{
    if (!e)
        return;
    if (e->session) {
        e->session_free(e->session);
        e->flush_learning(MSIME_ENGINE_FLUSH_STOP_THREAD);
    }
    if (e->handle)
        dlclose(e->handle);
    g_free(e);
}
