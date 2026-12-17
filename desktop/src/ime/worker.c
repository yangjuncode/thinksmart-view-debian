// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include <sys/eventfd.h>
#include <unistd.h>

#ifndef IME_PREFIX
#define IME_PREFIX "/usr/local"
#endif
struct worker {
    GThread *thread;
    GAsyncQueue *in, *out;
    int fd;
    struct request stop;
};

void result_free(struct result *r)
{
    if (!r)
        return;
    for (int i = 0; i < r->count; i++)
        g_free((char *)r->words[i]);
    g_free(r->commit);
    g_free(r->preedit);
    g_free(r);
}

static gpointer run(gpointer data)
{
    struct worker *w = data;
    struct engine *e = NULL;
    g_autofree char *user = g_build_filename(g_get_user_data_dir(), "thinksmart-ime", NULL);
    g_autofree char *cache = g_build_filename(g_get_user_cache_dir(), "thinksmart-ime", NULL);
    for (;;) {
        struct request *req = g_async_queue_pop(w->in);
        if (req == &w->stop)
            break;
        if (req->action == LOAD && !e)
            e = engine_open(IME_PREFIX "/lib/thinksmart-ime/libmsime_engine.so", IME_PREFIX "/share/thinksmart-ime", user, cache);
        struct result *r = g_new0(struct result, 1);
        r->request = *req;
        g_free(req);
        engine_run(e, r);
        if (r->request.action == RESET) {
            if (r->failed) {
                engine_close(e);
                e = NULL;
            }
            result_free(r);
            continue;
        }
        g_async_queue_push(w->out, r);
        while (eventfd_write(w->fd, 1) && errno == EINTR) {}
    }
    engine_close(e);
    return NULL;
}

struct worker *worker_start(void)
{
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK | EFD_SEMAPHORE);
    if (fd < 0)
        return NULL;
    struct worker *w = g_new0(struct worker, 1);
    w->fd = fd;
    w->in = g_async_queue_new_full(g_free);
    w->out = g_async_queue_new_full((GDestroyNotify)result_free);
    w->thread = g_thread_new("quanpin", run, w);
    return w;
}

int worker_fd(struct worker *w) { return w ? w->fd : -1; }

static void discard(struct worker *w)
{
    gpointer p;
    while ((p = g_async_queue_try_pop(w->in)))
        g_free(p);
}

void worker_send(struct worker *w, struct request req)
{
    if (req.action == RESET)
        discard(w);
    g_async_queue_push(w->in, g_memdup2(&req, sizeof req));
}

struct result *worker_receive(struct worker *w)
{
    eventfd_t token;
    if (!w || eventfd_read(w->fd, &token))
        return NULL;
    return g_async_queue_try_pop(w->out);
}

void worker_stop(struct worker *w)
{
    if (!w)
        return;
    discard(w);
    g_async_queue_push(w->in, &w->stop);
    g_thread_join(w->thread);
    g_async_queue_unref(w->in);
    g_async_queue_unref(w->out);
    close(w->fd);
    g_free(w);
}
