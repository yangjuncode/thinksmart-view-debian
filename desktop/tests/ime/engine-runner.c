// SPDX-License-Identifier: GPL-3.0-or-later
#include <msime_engine.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "check failed at %d\n", __LINE__); exit(1); } } while (0)

static msime_engine_session *session;
static msime_engine_state state;
static double samples[110];
static size_t count;

static double now(void)
{
    struct timespec t;
    REQUIRE(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static long pss(void)
{
    FILE *f = fopen("/proc/self/smaps_rollup", "r");
    char line[256];
    long value = -1;
    if (f) {
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "Pss: %ld", &value) == 1)
                break;
        fclose(f);
    }
    return value;
}

static int compare(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static int same(msime_engine_str s, const char *expected)
{
    return s.len == strlen(expected) && !memcmp(s.ptr, expected, s.len);
}

static void refresh(void)
{
    state = (msime_engine_state){.struct_size = sizeof state};
    REQUIRE(msime_engine_state_get(session, &state) == MSIME_ENGINE_OK);
}

static int candidate(const char *word)
{
    int rank = -1;
    for (uint32_t i = 0; i < state.candidate_count && i < 32; i++) {
        msime_engine_candidate c = {.struct_size = sizeof c};
        REQUIRE(msime_engine_candidate_get(session, state.revision, i, &c) == MSIME_ENGINE_OK);
        if (word && same(c.word, word) && rank < 0)
            rank = (int)i;
    }
    return rank;
}

static void type(const char *keys, int measure)
{
    for (; *keys; keys++) {
        msime_engine_result r = {.struct_size = sizeof r};
        double start = now();
        REQUIRE(msime_engine_key_char(session, *keys, 0, &r) == MSIME_ENGINE_OK && r.handled);
        refresh();
        candidate(NULL);
        double elapsed = now() - start;
        if (measure) {
            REQUIRE(count < sizeof samples / sizeof *samples);
            samples[count++] = elapsed;
        }
    }
}

static void choose(const char *word, int partial, int report)
{
    int i = candidate(word);
    REQUIRE(i >= 0);
    if (report)
        printf("rank=%d ", i + 1);
    msime_engine_result r = {.struct_size = sizeof r};
    REQUIRE(msime_engine_select(session, state.revision + 1, i, &r) == MSIME_ENGINE_STALE);
    r = (msime_engine_result){.struct_size = sizeof r};
    REQUIRE(msime_engine_select(session, state.revision, i, &r) == MSIME_ENGINE_OK);
    REQUIRE(r.has_commit && same(r.commit, word));
    refresh();
    REQUIRE((state.editing_text.len != 0) == partial);
}

int main(int argc, char **argv)
{
    if (argc != 4)
        return 2;
    umask(0077);
    for (int i = 1; i < argc; i++)
        REQUIRE(argv[i][0] == '/' && !strpbrk(argv[i], "\"\\\n\r\t"));
    double start = now();
    uint32_t abi = msime_engine_abi_version();
    REQUIRE((abi >> 16) == MSIME_ENGINE_ABI_MAJOR && (abi & 65535) >= MSIME_ENGINE_ABI_MINOR);
    msime_engine_paths paths = {.struct_size = sizeof paths, .resources = {argv[1], strlen(argv[1])},
        .user_data = {argv[2], strlen(argv[2])}, .cache = {argv[3], strlen(argv[3])}};
    char *dir = NULL;
    const char id[] = "dict-v2_0_41";
    REQUIRE(msime_engine_prepare_runtime(&paths, id, sizeof id - 1, &dir) == MSIME_ENGINE_OK);
    char options[8192];
    int len = snprintf(options, sizeof options, "{\"version\":1,\"scheme\":\"quanpin\",\"learning\":false,"
        "\"personal_context\":false,\"enabled_schemes\":[\"quanpin\"],\"paths\":{\"resources\":\"%s\","
        "\"user_data\":\"%s\",\"cache\":\"%s\",\"dictionaries\":\"%s\"}}", argv[1], argv[2], argv[3], dir);
    msime_engine_string_free(dir);
    REQUIRE(len > 0 && (size_t)len < sizeof options);
    REQUIRE(msime_engine_session_new(options, len, &session) == MSIME_ENGINE_OK);
    double init = now() - start;
    long initial = pss();
    start = now();
    type("n", 0);
    double first = now() - start;
    printf("abi=%u.%u init_ms=%.2f first_ms=%.2f init_pss_kib=%ld\n", abi >> 16, abi & 65535, init, first, initial);
    type("ihaoshijie", 0);
    choose("你好世界", 0, 1);
    type("xi'an", 0);
    choose("西安", 0, 1);
    type("nihao", 0);
    choose("你", 1, 1);
    choose("好", 0, 1);
    type("shi", 0);
    REQUIRE(state.candidate_count > 5);
    msime_engine_result r = {.struct_size = sizeof r};
    REQUIRE(msime_engine_command(session, MSIME_ENGINE_COMMAND_BACKSPACE, &r) == MSIME_ENGINE_OK);
    refresh();
    REQUIRE(same(state.editing_text, "sh"));
    type("ijiezhongguorenminshenghuo", 0);
    REQUIRE(msime_engine_command(session, MSIME_ENGINE_COMMAND_CANCEL, &r) == MSIME_ENGINE_OK);
    refresh();
    REQUIRE(!state.editing_text.len && !state.candidate_count);
    long peak = initial;
    for (int i = 0; i < 10; i++) {
        type("nihaoshijie", 1);
        choose("你好世界", 0, 0);
        long value = pss();
        if (value > peak)
            peak = value;
    }
    REQUIRE(count == 110);
    qsort(samples, count, sizeof *samples, compare);
    printf("\nn=%zu p50_ms=%.2f p95_ms=%.2f sampled_max_kib=%ld end_pss_kib=%ld\n",
           count, samples[54], samples[104], peak, pss());
    REQUIRE(msime_engine_set_int(session, MSIME_ENGINE_OPTION_DEDICATED_ENGLISH, 1) == MSIME_ENGINE_OK);
    type("hel", 0);
    REQUIRE(state.flags & MSIME_ENGINE_STATE_DEDICATED_ENGLISH);
    choose("hello", 0, 1);
    type("hel", 0);
    REQUIRE(msime_engine_command(session, MSIME_ENGINE_COMMAND_COMMIT_RAW_WITHOUT_LEARNING, &r) == MSIME_ENGINE_OK);
    REQUIRE(same(r.commit, "hel"));
    REQUIRE(msime_engine_set_int(session, MSIME_ENGINE_OPTION_DEDICATED_ENGLISH, 0) == MSIME_ENGINE_OK);
    type("nihao", 0);
    choose("你好", 0, 0);
    REQUIRE(msime_engine_session_free(session) == MSIME_ENGINE_OK);
    return 0;
}
