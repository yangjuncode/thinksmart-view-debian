// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include <glib.h>
#include <pipewire/pipewire.h>

#include "audio_capture.hpp"

namespace {

std::atomic<bool> toggle{false};
std::atomic<bool> stop{false};
std::atomic<uint64_t> blocks{0};
std::atomic<uint64_t> mismatched{0};

std::unique_ptr<wake::AudioCapture> capture;
GMainLoop *loop = nullptr;
guint timer = 0;
bool enabled = false;

void onSignal(int signum) {
    if (signum == SIGUSR1) toggle.store(true);
    if (signum == SIGTERM || signum == SIGINT) stop.store(true);
}

gboolean tick(gpointer) {
    if (stop.load()) {
        g_main_loop_quit(loop);
        return G_SOURCE_CONTINUE;
    }
    if (toggle.exchange(false)) {
        enabled = !enabled;
        capture->setEnabled(enabled);
    }
    const wake::CaptureStatus status = capture->status();
    std::printf("status healthy=%d connected=%d listening=%d generation=%llu dropped=%llu samples=%llu "
                "blocks=%llu mismatched=%llu error=%s\n",
                status.audioHealthy ? 1 : 0, status.connected ? 1 : 0, status.listening ? 1 : 0,
                static_cast<unsigned long long>(status.generation),
                static_cast<unsigned long long>(status.dropped),
                static_cast<unsigned long long>(status.samples),
                static_cast<unsigned long long>(blocks.load()),
                static_cast<unsigned long long>(mismatched.load()), status.error.c_str());
    std::fflush(stdout);
    return G_SOURCE_CONTINUE;
}

}  // namespace

int main(int argc, char **argv) {
    pw_init(&argc, &argv);
    std::signal(SIGUSR1, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGINT, onSignal);
    GError *error = nullptr;
    GDBusConnection *session = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!session) {
        std::fprintf(stderr, "session bus: %s\n", error ? error->message : "unavailable");
        if (error) g_error_free(error);
        pw_deinit();
        return 1;
    }
    capture = std::make_unique<wake::AudioCapture>(session, [](uint64_t, const wake::Sample *, size_t count) {
        if (count != wake::kCaptureBlock) mismatched.fetch_add(1);
        blocks.fetch_add(1);
    });
    enabled = true;
    capture->setEnabled(true);
    loop = g_main_loop_new(nullptr, FALSE);
    timer = g_timeout_add(100, tick, nullptr);
    g_main_loop_run(loop);
    g_source_remove(timer);
    capture.reset();
    g_main_loop_unref(loop);
    g_object_unref(session);
    pw_deinit();
    return 0;
}
