// SPDX-License-Identifier: GPL-3.0-or-later
#include "client.hpp"

#include <glib.h>
#include <gtk/gtk.h>

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <utility>

namespace {
constexpr glong max_chars = 240;
constexpr int thread_values[] = {4, 6, 8};

struct Ui {
    GtkWidget *window = nullptr;
    GtkTextView *text = nullptr;
    GtkDropDown *voice = nullptr;
    GtkDropDown *threads = nullptr;
    GtkScale *volume = nullptr;
    GtkSpinButton *seed = nullptr;
    GtkButton *speak = nullptr;
    GtkButton *stop = nullptr;
    GtkSpinner *spinner = nullptr;
    GtkLabel *status = nullptr;
    std::thread worker;
    std::shared_ptr<std::atomic<bool>> cancel;
    std::string active_request_id;
    bool busy = false;
    bool close_pending = false;
};

Ui ui;

struct Job {
    std::string text;
    std::string request_id;
    int threads = 6;
    int voice_index = 0;
    double volume = 0.3;
    uint64_t seed = 42;
};

struct StatusMessage {
    std::string request_id;
    std::string text;
};

struct FinishMessage {
    std::string text;
};

gboolean status_idle(void *data) {
    auto *message = static_cast<StatusMessage *>(data);
    if (ui.window && ui.status && ui.active_request_id == message->request_id && ui.cancel && !ui.cancel->load())
        gtk_label_set_text(ui.status, message->text.c_str());
    delete message;
    return G_SOURCE_REMOVE;
}

gboolean finish_idle(void *data) {
    auto *message = static_cast<FinishMessage *>(data);
    if (ui.worker.joinable())
        ui.worker.join();
    ui.busy = false;
    ui.cancel.reset();
    ui.active_request_id.clear();
    if (!ui.window) {
        delete message;
        return G_SOURCE_REMOVE;
    }
    if (ui.speak)
        gtk_widget_set_sensitive(GTK_WIDGET(ui.speak), true);
    if (ui.stop)
        gtk_widget_set_sensitive(GTK_WIDGET(ui.stop), false);
    if (ui.spinner)
        gtk_spinner_stop(ui.spinner);
    if (ui.status)
        gtk_label_set_text(ui.status, message->text.c_str());
    if (ui.close_pending && ui.window)
        gtk_window_close(GTK_WINDOW(ui.window));
    delete message;
    return G_SOURCE_REMOVE;
}

void post_finish(const std::string &text) {
    g_idle_add(finish_idle, new FinishMessage{text});
}

std::string result_message(const tts::ClientResult &result) {
    if (result.ok)
        return "播放完成";
    if (result.final_event == "cancelled" || result.error_code == "cancelled")
        return "已停止";
    std::string message = "失败：";
    message += result.error_code.empty() ? "unknown" : result.error_code;
    if (!result.message.empty() && result.message != result.error_code) {
        message += "（";
        message += result.message;
        message += "）";
    }
    return message;
}

void worker_main(Job job, std::shared_ptr<std::atomic<bool>> cancel) {
    try {
        tts::Request request;
        request.operation = "speak";
        request.request_id = job.request_id;
        request.text = job.text;
        request.language = job.voice_index == 0 ? "zh" : "en";
        request.voice_id = job.voice_index == 0 ? "mei" : "amelia";
        request.seed = job.seed;
        request.volume = job.volume;
        request.threads = job.threads;
        request.deadline_ms = tts::default_deadline_ms;

        auto post_status = [&](const std::string &text) {
            g_idle_add(status_idle, new StatusMessage{job.request_id, text});
        };
        post_status("正在连接语音服务…");
        const auto result = tts::execute_request(tts::default_socket_path, request, cancel.get(),
            [&](const tts::ClientEvent &event) {
                if (event.event == "accepted")
                    post_status("请求已接受…");
                else if (event.event == "synthesis_started")
                    post_status("正在合成…");
                else if (event.event == "first_audio")
                    post_status("正在播放…");
            });
        post_finish(result_message(result));
    } catch (const std::exception &error) {
        post_finish(std::string("错误：") + error.what());
    } catch (...) {
        post_finish("未知错误");
    }
}

GtkWidget *string_dropdown(const char *const *items, size_t count) {
    GtkStringList *list = gtk_string_list_new(nullptr);
    for (size_t i = 0; i < count; ++i)
        gtk_string_list_append(list, items[i]);
    return gtk_drop_down_new(G_LIST_MODEL(list), nullptr);
}

void add_row(GtkGrid *grid, int row, const char *label, GtkWidget *widget) {
    GtkWidget *text = gtk_label_new(label);
    gtk_widget_set_halign(text, GTK_ALIGN_START);
    gtk_grid_attach(grid, text, 0, row, 1, 1);
    gtk_widget_set_hexpand(widget, true);
    gtk_grid_attach(grid, widget, 1, row, 1, 1);
}

void request_cancellation() {
    if (ui.cancel)
        ui.cancel->store(true, std::memory_order_relaxed);
}

void start_speech(GtkButton *, void *) {
    if (ui.busy || ui.close_pending)
        return;

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(ui.text);
    GtkTextIter begin, end;
    gtk_text_buffer_get_bounds(buffer, &begin, &end);
    char *raw_text = gtk_text_buffer_get_text(buffer, &begin, &end, false);
    std::string text = raw_text ? raw_text : "";
    g_free(raw_text);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '\t'))
        text.pop_back();

    const glong chars = text.empty() ? 0 : g_utf8_strlen(text.c_str(), -1);
    if (!chars) {
        gtk_label_set_text(ui.status, "请输入要朗读的一句话");
        return;
    }
    if (chars > max_chars) {
        gtk_label_set_text(ui.status, "单句最长 240 个字符");
        return;
    }

    Job job;
    job.text = std::move(text);
    job.request_id = tts::generate_request_id();
    job.threads = thread_values[gtk_drop_down_get_selected(ui.threads)];
    job.voice_index = static_cast<int>(gtk_drop_down_get_selected(ui.voice));
    job.volume = gtk_range_get_value(GTK_RANGE(ui.volume));
    job.seed = static_cast<uint64_t>(gtk_spin_button_get_value_as_int(ui.seed));

    ui.cancel = std::make_shared<std::atomic<bool>>(false);
    ui.active_request_id = job.request_id;
    ui.busy = true;
    gtk_widget_set_sensitive(GTK_WIDGET(ui.speak), false);
    gtk_widget_set_sensitive(GTK_WIDGET(ui.stop), true);
    gtk_spinner_start(ui.spinner);
    gtk_label_set_text(ui.status, "正在准备…");
    ui.worker = std::thread(worker_main, std::move(job), ui.cancel);
}

void stop_speech(GtkButton *, void *) {
    request_cancellation();
    gtk_widget_set_sensitive(GTK_WIDGET(ui.stop), false);
    gtk_label_set_text(ui.status, "正在停止…");
}

gboolean close_request(GtkWindow *, void *) {
    if (!ui.busy)
        return false;
    ui.close_pending = true;
    request_cancellation();
    gtk_label_set_text(ui.status, "正在停止后退出…");
    return true;
}

void activate(GtkApplication *application, void *) {
    if (ui.window) {
        gtk_window_present(GTK_WINDOW(ui.window));
        return;
    }
    ui.window = gtk_application_window_new(application);
    g_object_add_weak_pointer(G_OBJECT(ui.window), reinterpret_cast<gpointer *>(&ui.window));
    gtk_window_set_title(GTK_WINDOW(ui.window), "NeuTTS 朗读测试");
    gtk_window_set_default_size(GTK_WINDOW(ui.window), 760, 560);
    g_signal_connect(ui.window, "close-request", G_CALLBACK(close_request), nullptr);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_top(root, 12);
    gtk_widget_set_margin_bottom(root, 12);
    gtk_widget_set_margin_start(root, 12);
    gtk_widget_set_margin_end(root, 12);
    gtk_window_set_child(GTK_WINDOW(ui.window), root);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, true);
    ui.text = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_wrap_mode(ui.text, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_top_margin(ui.text, 10);
    gtk_text_view_set_bottom_margin(ui.text, 10);
    gtk_text_view_set_left_margin(ui.text, 10);
    gtk_text_view_set_right_margin(ui.text, 10);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(ui.text),
                             "你好，我是 ThinkSmart View 的本地语音测试。", -1);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(ui.text));
    gtk_box_append(GTK_BOX(root), scroll);

    GtkWidget *quick = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(quick), 8);
    gtk_grid_set_row_spacing(GTK_GRID(quick), 8);
    gtk_box_append(GTK_BOX(root), quick);

    const char *const voices[] = {"中文 Mei", "English Amelia"};
    ui.voice = GTK_DROP_DOWN(string_dropdown(voices, 2));
    gtk_drop_down_set_selected(ui.voice, 0);
    add_row(GTK_GRID(quick), 0, "声音", GTK_WIDGET(ui.voice));

    ui.volume = GTK_SCALE(gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 1.0, 0.05));
    gtk_range_set_value(GTK_RANGE(ui.volume), 0.3);
    gtk_scale_set_digits(ui.volume, 2);
    gtk_scale_set_value_pos(ui.volume, GTK_POS_RIGHT);
    add_row(GTK_GRID(quick), 1, "音量", GTK_WIDGET(ui.volume));

    GtkWidget *advanced = gtk_expander_new("参数");
    gtk_box_append(GTK_BOX(root), advanced);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_expander_set_child(GTK_EXPANDER(advanced), grid);

    const char *const thread_names[] = {"4", "6", "8"};
    ui.threads = GTK_DROP_DOWN(string_dropdown(thread_names, 3));
    gtk_drop_down_set_selected(ui.threads, 1);
    add_row(GTK_GRID(grid), 0, "线程", GTK_WIDGET(ui.threads));

    ui.seed = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(0, 999999, 1));
    gtk_spin_button_set_value(ui.seed, 42);
    add_row(GTK_GRID(grid), 1, "Seed", GTK_WIDGET(ui.seed));

    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(root), buttons);
    ui.speak = GTK_BUTTON(gtk_button_new_with_label("朗读"));
    ui.stop = GTK_BUTTON(gtk_button_new_with_label("停止"));
    gtk_widget_set_sensitive(GTK_WIDGET(ui.stop), false);
    ui.spinner = GTK_SPINNER(gtk_spinner_new());
    ui.status = GTK_LABEL(gtk_label_new("就绪"));
    gtk_label_set_xalign(ui.status, 0.0f);
    gtk_widget_set_hexpand(GTK_WIDGET(ui.status), true);
    gtk_box_append(GTK_BOX(buttons), GTK_WIDGET(ui.speak));
    gtk_box_append(GTK_BOX(buttons), GTK_WIDGET(ui.stop));
    gtk_box_append(GTK_BOX(buttons), GTK_WIDGET(ui.spinner));
    gtk_box_append(GTK_BOX(buttons), GTK_WIDGET(ui.status));
    g_signal_connect(ui.speak, "clicked", G_CALLBACK(start_speech), nullptr);
    g_signal_connect(ui.stop, "clicked", G_CALLBACK(stop_speech), nullptr);

    gtk_window_present(GTK_WINDOW(ui.window));
}
} // namespace

int main(int argc, char **argv) {
    GtkApplication *application = gtk_application_new("org.thinksmart.TTSDemo", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(application, "activate", G_CALLBACK(activate), nullptr);
    g_signal_connect(application, "window-removed", G_CALLBACK(+[](GtkApplication *, GtkWindow *window, void *) {
        if (ui.window != GTK_WIDGET(window))
            return;
        request_cancellation();
        g_object_remove_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer *>(&ui.window));
        ui.window = nullptr;
        ui.status = nullptr;
        ui.speak = nullptr;
        ui.stop = nullptr;
        ui.spinner = nullptr;
        ui.close_pending = false;
    }), nullptr);
    const int status = g_application_run(G_APPLICATION(application), argc, argv);
    request_cancellation();
    if (ui.worker.joinable())
        ui.worker.join();
    g_object_unref(application);
    return status;
}
