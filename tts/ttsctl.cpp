// SPDX-License-Identifier: GPL-3.0-or-later
#include "client.hpp"
#include "pcm_format.hpp"

#include <glib.h>
#include <json-c/json.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace tts {
namespace {

void usage(const char *argv0) {
    std::fprintf(stderr,
        "usage:\n"
        "  %1$s [--socket PATH] status\n"
        "  %1$s [--socket PATH] voices\n"
        "  %1$s [--socket PATH] cancel --request-id ID\n"
        "  %1$s [--socket PATH] text-to-pcm [--text TEXT] [--language zh|en] [--voice mei|amelia]\n"
        "       [--format f32le|s16le|wav-f32le|wav-s16le] [--seed N] [--deadline-ms N]\n"
        "       [--threads 4|6|8] [--request-id ID] [--output FILE]\n"
        "  %1$s [--socket PATH] speak [--text TEXT] [--language zh|en] [--voice mei|amelia]\n"
        "       [--volume 0..1] [--seed N] [--deadline-ms N] [--threads 4|6|8] [--request-id ID]\n"
        "Text is read from standard input when --text is omitted.\n",
        argv0);
}

bool parse_int64(const std::string &text, int64_t minimum, int64_t maximum, int64_t &value) {
    if (text.empty())
        return false;
    char *end = nullptr;
    errno = 0;
    const long long parsed = std::strtoll(text.c_str(), &end, 10);
    if (errno || !end || *end || parsed < minimum || parsed > maximum)
        return false;
    value = parsed;
    return true;
}

bool parse_double(const std::string &text, double minimum, double maximum, double &value) {
    if (text.empty())
        return false;
    char *end = nullptr;
    errno = 0;
    const double parsed = std::strtod(text.c_str(), &end);
    if (errno || !end || *end || parsed < minimum || parsed > maximum)
        return false;
    value = parsed;
    return true;
}

std::string read_stdin_text() {
    std::string out;
    std::vector<char> buffer(8192);
    for (;;) {
        const ssize_t count = read(STDIN_FILENO, buffer.data(), buffer.size());
        if (count == 0)
            break;
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return {};
        }
        out.append(buffer.data(), static_cast<size_t>(count));
        if (out.size() > max_request_bytes / 2)
            return {};
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
        out.pop_back();
    return out;
}

std::string final_raw_json(const ClientResult &result) {
    return result.final_received ? result.final_raw_json : std::string();
}

bool json_bool_field(const std::string &payload, const char *name, bool fallback) {
    json_object *root = json_tokener_parse(payload.c_str());
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root)
            json_object_put(root);
        return fallback;
    }
    json_object *field = nullptr;
    const bool value = json_object_object_get_ex(root, name, &field) &&
                       json_object_is_type(field, json_type_boolean) ? json_object_get_boolean(field) : fallback;
    json_object_put(root);
    return value;
}

bool write_all_fd(int fd, const uint8_t *data, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        const ssize_t count = write(fd, data + offset, size - offset);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        offset += static_cast<size_t>(count);
    }
    return true;
}

bool write_output_atomic(const std::string &path, const std::vector<uint8_t> &data, std::string &error) {
    if (path.empty() || path == "-")
        return write_all_fd(STDOUT_FILENO, data.data(), data.size());

    const std::string slashless = path;
    const size_t slash = slashless.find_last_of('/');
    const std::string directory = slash == std::string::npos ? "." : slash == 0 ? "/" : slashless.substr(0, slash);
    const std::string basename = slash == std::string::npos ? slashless : slashless.substr(slash + 1);
    if (basename.empty()) {
        error = "output path has no file name";
        return false;
    }
    const std::string pattern = directory + "/." + basename + ".tmpXXXXXX";
    std::vector<char> temporary(pattern.begin(), pattern.end());
    temporary.push_back('\0');
    const int fd = mkstemp(temporary.data());
    if (fd < 0) {
        error = strerror(errno);
        return false;
    }
    bool ok = fchmod(fd, 0600) == 0 && write_all_fd(fd, data.data(), data.size());
    if (ok && fsync(fd) != 0)
        ok = false;
    if (close(fd) != 0)
        ok = false;
    if (!ok) {
        error = strerror(errno);
        unlink(temporary.data());
        return false;
    }
    if (link(temporary.data(), path.c_str()) != 0) {
        error = errno == EEXIST ? "output file already exists" : strerror(errno);
        unlink(temporary.data());
        return false;
    }
    unlink(temporary.data());
    const int dirfd = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (dirfd >= 0) {
        fsync(dirfd);
        close(dirfd);
    }
    return true;
}

struct CommonOptions {
    std::string socket = default_socket_path;
};

int print_result(const ClientResult &result, bool binary_operation) {
    const std::string raw = final_raw_json(result);
    FILE *output = binary_operation ? stderr : stdout;
    if (!raw.empty())
        std::fprintf(output, "%s\n", raw.c_str());
    else
        std::fprintf(stderr, "{\"event\":\"error\",\"error_code\":\"%s\",\"message\":\"%s\"}\n",
                     result.error_code.c_str(), result.message.c_str());
    if (result.final_event == "cancelled")
        return 3;
    return result.ok ? 0 : 1;
}

int control_main(const std::string &operation, const CommonOptions &common) {
    const ClientResult result = control_request(common.socket, operation);
    return print_result(result, false);
}

int cancel_main(const std::string &id, const CommonOptions &common) {
    if (id.empty() || !valid_request_id(id)) {
        std::fprintf(stderr, "cancel requires a valid --request-id\n");
        return 2;
    }
    const ClientResult result = cancel_request(common.socket, id);
    if (result.final_event == "cancel_result" && !json_bool_field(final_raw_json(result), "cancelled", false)) {
        if (!final_raw_json(result).empty())
            std::fprintf(stdout, "%s\n", final_raw_json(result).c_str());
        return 1;
    }
    return print_result(result, false);
}

struct SynthesisOptions {
    std::optional<std::string> text;
    std::optional<std::string> language;
    std::optional<std::string> voice;
    std::optional<std::string> format;
    std::optional<std::string> output;
    std::optional<std::string> request_id;
    std::optional<int64_t> seed;
    std::optional<int64_t> deadline;
    std::optional<int64_t> threads;
    std::optional<double> volume;
};

bool parse_synthesis_options(int argc, char **argv, int start, bool speak, SynthesisOptions &options) {
    for (int i = start; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&](std::string &out) {
            if (i + 1 >= argc)
                return false;
            out = argv[++i];
            return true;
        };
        std::string text;
        if (arg == "--text") {
            if (!value(text)) return false;
            options.text = text;
        } else if (arg == "--language") {
            if (!value(text)) return false;
            options.language = text;
        } else if (arg == "--voice" || arg == "--voice-id") {
            if (!value(text)) return false;
            options.voice = text;
        } else if (arg == "--format") {
            if (!value(text) || speak) return false;
            options.format = text;
        } else if (arg == "--output") {
            if (!value(text) || speak) return false;
            options.output = text;
        } else if (arg == "--request-id") {
            if (!value(text)) return false;
            options.request_id = text;
        } else if (arg == "--seed") {
            if (!value(text)) return false;
            int64_t parsed = 0;
            if (!parse_int64(text, 0, INT64_MAX, parsed)) return false;
            options.seed = parsed;
        } else if (arg == "--deadline-ms") {
            if (!value(text)) return false;
            int64_t parsed = 0;
            if (!parse_int64(text, min_deadline_ms, max_deadline_ms, parsed)) return false;
            options.deadline = parsed;
        } else if (arg == "--threads") {
            if (!value(text)) return false;
            int64_t parsed = 0;
            if (!parse_int64(text, 4, 8, parsed) || (parsed != 4 && parsed != 6 && parsed != 8)) return false;
            options.threads = parsed;
        } else if (arg == "--volume") {
            if (!value(text) || !speak) return false;
            double parsed = 0;
            if (!parse_double(text, 0.0, 1.0, parsed)) return false;
            options.volume = parsed;
        } else {
            return false;
        }
    }
    return true;
}

Request make_request(const std::string &operation, const SynthesisOptions &options) {
    Request request;
    request.operation = operation;
    request.text = options.text;
    request.language = options.language;
    request.voice_id = options.voice;
    request.format = options.format;
    request.request_id = options.request_id;
    if (options.seed)
        request.seed = static_cast<uint64_t>(*options.seed);
    if (options.deadline)
        request.deadline_ms = static_cast<int>(*options.deadline);
    if (options.threads)
        request.threads = static_cast<int>(*options.threads);
    if (options.volume)
        request.volume = *options.volume;
    return request;
}

int synthesis_main(const std::string &operation, const CommonOptions &common,
                   const SynthesisOptions &options) {
    SynthesisOptions copy = options;
    if (!copy.text) {
        copy.text = read_stdin_text();
        if (copy.text->empty()) {
            std::fprintf(stderr, "missing --text or standard input text\n");
            return 2;
        }
    }
    if (!g_utf8_validate(copy.text->data(), static_cast<gssize>(copy.text->size()), nullptr)) {
        std::fprintf(stderr, "text is not valid UTF-8\n");
        return 2;
    }
    if (copy.request_id && !valid_request_id(*copy.request_id)) {
        std::fprintf(stderr, "invalid request id\n");
        return 2;
    }

    Request request = make_request(operation, copy);
    const bool pcm_operation = operation == "text-to-pcm";
    const ClientResult result = execute_request(common.socket, request);
    if (!pcm_operation)
        return print_result(result, false);

    if (!result.ok) {
        if (!result.pcm.empty())
            std::fprintf(stderr, "discarding %zu bytes of partial PCM\n", result.pcm.size());
        return print_result(result, true);
    }

    PcmFormat format = PcmFormat::f32le;
    if (!parse_pcm_format(copy.format.value_or("f32le"), format)) {
        std::fprintf(stderr, "unsupported format\n");
        return 2;
    }
    std::vector<uint8_t> output;
    if (pcm_format_is_wav(format)) {
        output = wav_header(format, static_cast<uint32_t>(result.pcm.size()));
        output.insert(output.end(), result.pcm.begin(), result.pcm.end());
    } else {
        output = result.pcm;
    }
    std::string error;
    if (!write_output_atomic(copy.output.value_or("-"), output, error)) {
        std::fprintf(stderr, "output error: %s\n", error.c_str());
        return 1;
    }
    return print_result(result, true);
}

} // namespace
} // namespace tts

int main(int argc, char **argv) {
    using namespace tts;
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }
    CommonOptions common;
    int index = 1;
    while (index + 1 < argc && argv[index] == std::string("--socket")) {
        common.socket = argv[index + 1];
        index += 2;
    }
    if (index >= argc) {
        usage(argv[0]);
        return 2;
    }
    const std::string operation = argv[index++];
    if (operation == "status" || operation == "voices") {
        if (index != argc) {
            usage(argv[0]);
            return 2;
        }
        return control_main(operation, common);
    }
    if (operation == "cancel") {
        std::string id;
        if (index + 2 == argc && argv[index] == std::string("--request-id"))
            id = argv[index + 1];
        else {
            usage(argv[0]);
            return 2;
        }
        return cancel_main(id, common);
    }
    if (operation == "text-to-pcm" || operation == "speak") {
        SynthesisOptions options;
        if (!parse_synthesis_options(argc, argv, index, operation == "speak", options)) {
            usage(argv[0]);
            return 2;
        }
        return synthesis_main(operation, common, options);
    }
    usage(argv[0]);
    return 2;
}
