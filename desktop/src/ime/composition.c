// SPDX-License-Identifier: GPL-3.0-or-later
#include "composition.h"

static void submit(struct composition *c, const struct ime_policy *p, enum action action, uint32_t value)
{
    worker_send(c->worker, (struct request){.focus = p->focus_gen, .generation = c->generation,
        .sequence = ++c->sent, .revision = c->view ? c->view->revision : 0, .action = action, .value = value});
}

void composition_cancel(struct composition *c)
{
    if (c->worker && c->sent)
        worker_send(c->worker, (struct request){.action = RESET});
    result_free(c->view);
    c->view = NULL;
    c->generation++;
    c->sent = c->received = 0;
    c->ready = c->loading = c->selecting = false;
    memset(c->prefix, 0, sizeof c->prefix);
    c->page = 0;
}

static bool allowed(const struct ime_policy *p)
{
    return (p->page == IME_PAGE_LETTERS || p->lang == IME_LANG_ZH) &&
           p->active && p->visible && p->suggestions_enabled && !p->blocked && !p->sensitive &&
           !p->pending_boundary && !p->pending_activate && !p->pending_deactivate;
}

void composition_load(struct composition *c, const struct ime_policy *p)
{
    if (!allowed(p) || c->ready || c->loading || c->failed)
        return;
    if (!c->worker)
        c->worker = worker_start();
    if (!c->worker) {
        c->failed = true;
        return;
    }
    c->loading = true;
    submit(c, p, LOAD, p->lang);
}

bool composition_accept(struct composition *c, const struct ime_policy *p, struct result *r)
{
    struct request req = r->request;
    if (!allowed(p) || req.focus != p->focus_gen || req.generation != c->generation ||
        req.sequence != c->received + 1 || req.sequence > c->sent) {
        result_free(r);
        return false;
    }
    c->received++;
    c->loading = false;
    if (req.action == SELECT)
        c->selecting = false;
    if (r->failed) {
        result_free(r);
        composition_cancel(c);
        c->failed = true;
        c->ready = false;
        return false;
    }
    c->ready = true;
    if (p->lang == IME_LANG_EN) {
        size_t len = strlen(c->prefix);
        int n = 0;
        for (int i = 0; i < r->count; i++) {
            const char *word = r->words[i];
            if (len && c->sent == c->received && !g_ascii_strncasecmp(word, c->prefix, len) && word[len])
                r->words[n++] = word;
            else
                g_free((char *)word);
        }
        r->count = n;
    }
    result_free(c->view);
    c->view = r;
    c->page = 0;
    return true;
}

bool composition_key(struct composition *c, const struct ime_policy *p, const struct ime_layout *layout,
                     const struct ime_key *key)
{
    if (!allowed(p) || c->failed)
        return false;
    if (p->lang == IME_LANG_EN && key->type != IME_KEY_CAND_NEXT && key->type != IME_KEY_CAND_PREV) {
        size_t n = strlen(c->prefix);
        if (key->letter && n + 1 < sizeof c->prefix && c->sent - c->received < 64) {
            c->prefix[n] = key->text[0];
            submit(c, p, TYPE, key->label_lower[0]);
        } else if (key->type == IME_KEY_BACKSPACE && n > 1 && c->sent - c->received < 64) {
            c->prefix[n - 1] = 0;
            submit(c, p, ERASE, 0);
        } else if (n) {
            composition_cancel(c);
        }
        return false;
    }
    if ((!c->ready && !c->loading) || c->sent - c->received >= 64)
        return true;
    bool pending = c->sent != c->received;
    bool editing = c->view && c->view->preedit && *c->view->preedit;
    int index = key->candidate_index;
    switch (key->type) {
    case IME_KEY_CHAR:
        if (key->letter && !key->shift)
            submit(c, p, TYPE, key->label_lower[0]);
        else if ((editing || pending) && !strcmp(key->text, "'"))
            submit(c, p, TYPE, '\'');
        else
            return pending || editing;
        break;
    case IME_KEY_BACKSPACE:
        if (!editing && !pending)
            return false;
        submit(c, p, ERASE, 0);
        break;
    case IME_KEY_CAND_NEXT:
    case IME_KEY_CAND_PREV:
        if (!pending && !key->disabled)
            c->page += key->type == IME_KEY_CAND_NEXT ? 1 : -1;
        break;
    case IME_KEY_ENTER:
    case IME_KEY_SPACE:
        if (pending)
            return true;
        if (!editing)
            return false;
        if (!c->view->count) {
            composition_cancel(c);
            return true;
        }
        index = layout->nkeys > layout->base_nkeys ? layout->keys[layout->base_nkeys].candidate_index : 0;
        G_GNUC_FALLTHROUGH;
    case IME_KEY_CANDIDATE:
        if (!pending && editing && !c->selecting && index >= 0 && index < c->view->count) {
            c->selecting = true;
            submit(c, p, SELECT, index);
        }
        break;
    default: return false;
    }
    return true;
}
