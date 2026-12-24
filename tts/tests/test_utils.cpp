// SPDX-License-Identifier: GPL-3.0-or-later
#include "../client.hpp"
#include "../pcm_format.hpp"
#include "../text_split.hpp"

#include <json-c/json.h>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <cstdlib>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
int failures = 0;

void expect(bool condition, const char *name) {
    if (!condition) {
        std::cerr << "FAIL " << name << '\n';
        ++failures;
    }
}

uint32_t u32le(const std::vector<uint8_t> &bytes, size_t offset) {
    return static_cast<uint32_t>(bytes[offset]) |
           static_cast<uint32_t>(bytes[offset + 1]) << 8 |
           static_cast<uint32_t>(bytes[offset + 2]) << 16 |
           static_cast<uint32_t>(bytes[offset + 3]) << 24;
}

uint16_t u16le(const std::vector<uint8_t> &bytes, size_t offset) {
    return static_cast<uint16_t>(bytes[offset] | bytes[offset + 1] << 8);
}

void test_formats() {
    using namespace tts;
    const float input[] = {0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 1.2f, -1.2f};
    const auto s16 = float_to_s16le(input);
    expect(s16.size() == std::size(input) * 2, "s16 byte count");
    expect(s16[0] == 0 && s16[1] == 0, "s16 zero");
    expect(s16[2] == 0x00 && s16[3] == 0x40, "s16 positive half rounding");
    expect(s16[6] == 0xff && s16[7] == 0x7f, "s16 positive full scale");
    expect(s16[8] == 0x01 && s16[9] == 0x80, "s16 negative full scale");
    expect(s16[10] == 0xff && s16[11] == 0x7f, "s16 positive clipping");
    expect(s16[12] == 0x01 && s16[13] == 0x80, "s16 negative clipping");
    expect(apply_linear_gain(0.8f, 0.25f) == 0.2f, "linear gain");

    const auto wav16 = wav_header(PcmFormat::wav_s16le, 480);
    expect(wav16.size() == 44, "wav header length");
    expect(std::memcmp(wav16.data(), "RIFF", 4) == 0, "wav RIFF tag");
    expect(std::memcmp(wav16.data() + 8, "WAVE", 4) == 0, "wav WAVE tag");
    expect(u16le(wav16, 20) == 1, "wav s16 format tag");
    expect(u32le(wav16, 24) == 24000, "wav rate");
    expect(u16le(wav16, 34) == 16, "wav s16 bits");
    expect(u32le(wav16, 40) == 480, "wav data bytes");
    const auto wav32 = wav_header(PcmFormat::wav_f32le, 960);
    expect(u16le(wav32, 20) == 3, "wav f32 format tag");
    expect(u16le(wav32, 34) == 32, "wav f32 bits");
}

void test_split() {
    using namespace tts;
    expect(split_tts_text("Hello... Next?!", "en").segments == std::vector<std::string>{"Hello...", "Next?!"},
           "punctuation runs stay together");
    SplitResult decimal = split_tts_text("圆周率约等于3.14。下一句。", "zh");
    expect(decimal.ok, "decimal split ok");
    expect(decimal.segments.size() == 2, "decimal sentence count");
    expect(decimal.segments[0].find("3.14") != std::string::npos, "decimal retained");

    SplitResult doctor = split_tts_text("Dr. Smith is here. Next sentence.", "en");
    expect(doctor.ok, "abbreviation split ok");
    expect(doctor.segments.size() == 2, "abbreviation sentence count");
    expect(doctor.segments[0] == "Dr. Smith is here.", "abbreviation first sentence");

    std::string long_zh;
    for (int i = 0; i < 80; ++i)
        long_zh += "字";
    SplitResult hard = split_tts_text(long_zh, "zh");
    expect(hard.ok, "hard split ok");
    expect(hard.segments.size() == 2, "hard split count");
    expect(utf8_length(hard.segments[0]) == 75, "hard split first length");
    expect(utf8_length(hard.segments[1]) == 5, "hard split second length");

    std::string long_en;
    for (int i = 0; i < 235; ++i)
        long_en += 'x';
    SplitResult hard_en = split_tts_text(long_en, "en");
    expect(hard_en.ok && hard_en.segments.size() == 2, "English hard split count");
    expect(utf8_length(hard_en.segments[0]) == 230, "English hard split first length");
    expect(utf8_length(hard_en.segments[1]) == 5, "English hard split second length");

    std::string sixteen;
    for (int i = 0; i < 16; ++i)
        sixteen += "短句。";
    SplitResult sixteen_result = split_tts_text(sixteen, "zh");
    expect(sixteen_result.ok && sixteen_result.segments.size() == 16, "exactly sixteen segments accepted");

    std::string too_long;
    for (int i = 0; i < 17; ++i)
        too_long += "短句。";
    SplitResult limited = split_tts_text(too_long, "zh");
    expect(!limited.ok && limited.error_code == "text_too_long", "segment count rejection");

    SplitResult invalid = split_tts_text(std::string("abc\xff", 4), "en");
    expect(!invalid.ok && invalid.error_code == "invalid_request", "invalid UTF-8 rejection");
}

void test_request_validation() {
    using namespace tts;
    ParseResult valid = parse_request_json(
        R"({"version":1,"operation":"speak","request_id":"test-1","text":"你好","language":"zh","voice_id":"mei","volume":0.5})");
    auto en = parse_request_json(R"({"version":1,"operation":"speak","text":"hi","language":"en"})");
    auto amelia = parse_request_json(R"({"version":1,"operation":"speak","text":"hi","voice_id":"amelia"})");
    expect(en.ok && en.request.voice_id == "amelia", "infer English voice");
    expect(amelia.ok && amelia.request.language == "en", "infer English language");
    expect(!parse_request_json(R"({"version":1,"operation":"speak","text":"hi","language":"zh","voice_id":"amelia"})").ok,
           "reject explicit mismatch");
    expect(valid.ok, "valid speak request");
    ParseResult unknown = parse_request_json(
        R"({"version":1,"operation":"speak","text":"你好","unexpected":true})");
    expect(!unknown.ok && unknown.error_code == "invalid_request", "unknown field rejection");
    ParseResult bad_volume = parse_request_json(
        R"({"version":1,"operation":"speak","text":"你好","volume":1.1})");
    expect(!bad_volume.ok && bad_volume.error_code == "unsupported_parameter", "volume range rejection");
    ParseResult wrong_type = parse_request_json(
        R"({"version":1,"operation":"speak","text":"你好","volume":"0.5"})");
    expect(!wrong_type.ok && wrong_type.error_code == "invalid_request", "volume type rejection");
    ParseResult pcm_volume = parse_request_json(
        R"({"version":1,"operation":"text-to-pcm","text":"你好","volume":0.5})");
    expect(!pcm_volume.ok && pcm_volume.error_code == "invalid_request", "PCM volume rejection");
    ParseResult bad_operation = parse_request_json(
        R"({"version":1,"operation":"clone","text":"x"})");
    expect(!bad_operation.ok && bad_operation.error_code == "unsupported_parameter", "unknown operation rejection");
    ParseResult cancel = parse_request_json(R"({"version":1,"operation":"cancel"})");
    expect(!cancel.ok && cancel.error_code == "invalid_request", "cancel id requirement");
    ParseResult empty_text = parse_request_json(R"({"version":1,"operation":"speak","text":""})");
    expect(!empty_text.ok && empty_text.error_code == "invalid_request", "empty text rejection");
    ParseResult trailing = parse_request_json(
        R"({"version":1,"operation":"status"}x)");
    expect(!trailing.ok && trailing.error_code == "invalid_request", "trailing garbage rejection");
    ParseResult trailing_space = parse_request_json(
        R"({"version":1,"operation":"status"})" " \n\t");
    expect(trailing_space.ok, "trailing JSON whitespace accepted");
    ParseResult escaped_nul = parse_request_json(
        R"({"version":1,"operation":"speak","text":"bad\u0000text"})");
    expect(!escaped_nul.ok && escaped_nul.error_code == "invalid_request", "escaped NUL rejection");
    ParseResult unknown_detail = parse_request_json(R"({"version":1,"operation":"status","surprise":true})");
    expect(!unknown_detail.ok && unknown_detail.message.find("surprise") != std::string::npos,
           "unknown field names the field");
}


bool write_all_blocking(int fd, const void *data, size_t size) {
    const auto *bytes = static_cast<const uint8_t *>(data);
    size_t offset = 0;
    while (offset < size) {
        const ssize_t count = write(fd, bytes + offset, size - offset);
        if (count <= 0)
            return false;
        offset += static_cast<size_t>(count);
    }
    return true;
}

bool write_json_frame_blocking(int fd, const std::string &payload) {
    const uint8_t type = 'J';
    uint8_t header[4];
    const uint32_t size = static_cast<uint32_t>(payload.size());
    for (size_t i = 0; i < 4; ++i)
        header[i] = static_cast<uint8_t>((size >> (24 - i * 8)) & 0xff);
    return write_all_blocking(fd, &type, 1) && write_all_blocking(fd, header, sizeof(header)) &&
           write_all_blocking(fd, payload.data(), payload.size());
}

void fake_nonterminal_server(int listener, bool send_terminal) {
    const int client = accept(listener, nullptr, nullptr);
    close(listener);
    if (client < 0)
        return;
    uint8_t header[4];
    size_t offset = 0;
    while (offset < sizeof(header)) {
        const ssize_t count = read(client, header + offset, sizeof(header) - offset);
        if (count <= 0) {
            close(client);
            return;
        }
        offset += static_cast<size_t>(count);
    }
    uint32_t request_size = 0;
    for (uint8_t byte : header)
        request_size = (request_size << 8) | byte;
    std::vector<uint8_t> ignored(request_size);
    offset = 0;
    while (offset < ignored.size()) {
        const ssize_t count = read(client, ignored.data() + offset, ignored.size() - offset);
        if (count <= 0) {
            close(client);
            return;
        }
        offset += static_cast<size_t>(count);
    }

    const std::string request(ignored.begin(), ignored.end());
    if (request.find("cancel") != std::string::npos) {
        write_json_frame_blocking(client, R"({"version":1,"event":"cancel_result","ok":false,"state":"not_found"})");
        close(client);
        return;
    }
    if (send_terminal)
        write_all_blocking(client, "P\0\0\0\4test", 9);
    write_json_frame_blocking(client,
        R"({"version":1,"event":"accepted","request_id":"terminal-test","queue_depth":1})");
    if (send_terminal) {
        write_json_frame_blocking(client,
            R"({"version":1,"event":"error","request_id":"terminal-test","ok":false,"error_code":"synthesis_error","message":"final failure"})");
    }
    close(client);
}

void test_client_terminal_events() {
    using namespace tts;
    char directory_template[] = "/tmp/thinksmart-tts-client-test.XXXXXX";
    const char *directory = mkdtemp(directory_template);
    expect(directory != nullptr, "client test temporary directory");
    if (!directory)
        return;
    const std::string socket_path = std::string(directory) + "/test.sock";

    for (int scenario : {0, 1, 2}) {
        const bool send_terminal = scenario != 0;
        const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
        expect(listener >= 0, "client test listener");
        if (listener < 0)
            break;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::strncpy(address.sun_path, socket_path.c_str(), sizeof(address.sun_path) - 1);
        unlink(socket_path.c_str());
        expect(bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0 &&
               listen(listener, 1) == 0, "client test listener bind");
        std::thread server(fake_nonterminal_server, listener, send_terminal);

        Request request;
        request.request_id = "terminal-test";
        request.text = "hello";
        size_t consumed = 0;
        request.operation = "text-to-pcm";
        const auto result = scenario == 2 ? cancel_request(socket_path, "missing") :
            execute_request(socket_path, request, nullptr, {}, [&](const uint8_t *, size_t n) { consumed += n; });
        server.join();
        unlink(socket_path.c_str());
        expect(result.transport_ok == send_terminal, "transport status independent of application error");
        if (scenario == 2) {
            expect(!result.ok && result.final_event == "cancel_result", "cancel not found is not success");
            continue;
        }
        if (send_terminal)
            expect(consumed == 4 && result.pcm.empty(), "callback consumes PCM without a second copy");

        if (!send_terminal) {
            expect(!result.final_received, "nonterminal event is not final");
            expect(result.final_event.empty(), "nonterminal final event remains empty");
            expect(result.final_raw_json.empty(), "nonterminal raw JSON is not final output");
            expect(result.error_code == "disconnected", "nonterminal close is a transport error");
            expect(!result.events.empty() && result.events.front().event == "accepted",
                   "accepted remains an intermediate event");
        } else {
            expect(result.final_received, "terminal error after accepted");
            expect(result.final_event == "error", "terminal error event kind");
            expect(result.final_raw_json.find("\"event\":\"error\"") != std::string::npos,
                   "terminal raw JSON is the final error");
            expect(result.final_raw_json.find("accepted") == std::string::npos,
                   "final output is not the accepted event");
        }
    }
    rmdir(directory);
}

int connect_unix(const char *path) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path, sizeof(address.sun_path) - 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int raw_main(const char *path, const std::string &payload) {
    const int fd = connect_unix(path);
    if (fd < 0) {
        std::cerr << "connect failed\n";
        return 1;
    }
    const uint32_t length = static_cast<uint32_t>(payload.size());
    uint8_t header[4];
    for (size_t i = 0; i < 4; ++i)
        header[i] = static_cast<uint8_t>((length >> (24 - i * 8)) & 0xff);
    if (write(fd, header, 4) != 4 || write(fd, payload.data(), payload.size()) != static_cast<ssize_t>(payload.size())) {
        close(fd);
        return 1;
    }
    for (;;) {
        uint8_t type = 0;
        ssize_t count = read(fd, &type, 1);
        if (count == 0)
            break;
        if (count != 1)
            continue;
        uint8_t sizes[4];
        if (read(fd, sizes, 4) != 4)
            break;
        uint32_t size = 0;
        for (uint8_t byte : sizes)
            size = (size << 8) | byte;
        std::vector<uint8_t> frame(size);
        size_t offset = 0;
        while (offset < size) {
            count = read(fd, frame.data() + offset, size - offset);
            if (count <= 0)
                break;
            offset += static_cast<size_t>(count);
        }
        if (type == 'J')
            std::cout << std::string(frame.begin(), frame.end()) << '\n';
        else
            std::cout << "P bytes=" << size << '\n';
    }
    close(fd);
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 2 && argv[1] == std::string("unit")) {
        test_formats();
        test_split();
        test_request_validation();
        test_client_terminal_events();
        if (!failures)
            std::cout << "unit_tests=pass\n";
        return failures ? 1 : 0;
    }
    if (argc == 4 && argv[1] == std::string("raw"))
        return raw_main(argv[2], argv[3]);
    std::cerr << "usage: " << argv[0] << " unit | raw SOCKET JSON\n";
    return 2;
}
