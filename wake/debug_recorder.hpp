// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "pcm.hpp"

namespace wake {

struct DebugSegment {
    PcmBuffer pcm;
    bool hit = false;
    double peakScore = 0.0;
    bool hasPeakScore = false;
};

class DebugRecorder {
public:
    static constexpr const char *kDefaultDir = "/tmp/wake-debug";
    static constexpr uint64_t kDefaultMaxBytes = 512ULL * 1024ULL * 1024ULL;
    static constexpr size_t kMaxPending = 8;

    explicit DebugRecorder(std::string dir = kDefaultDir, uint64_t maxBytes = kDefaultMaxBytes)
        : dir_(std::move(dir)), maxBytes_(maxBytes) {}

    ~DebugRecorder() { stop(); }

    DebugRecorder(const DebugRecorder &) = delete;
    DebugRecorder &operator=(const DebugRecorder &) = delete;

    void ensureDir() const {
        std::error_code ec;
        std::filesystem::create_directories(dir_, ec);
    }

    void enqueue(DebugSegment &&segment) {
        if (segment.pcm.empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return;
        if (!worker_.joinable()) {
            worker_ = std::thread([this]() { loop(); });
        }
        if (queue_.size() >= kMaxPending) {
            queue_.pop_front();
        }
        Item item;
        item.segment = std::move(segment);
        item.now = std::chrono::system_clock::now();
        queue_.push_back(std::move(item));
        cv_.notify_one();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        cv_.notify_one();
        if (worker_.joinable()) worker_.join();
    }

private:
    struct Item {
        DebugSegment segment;
        std::chrono::system_clock::time_point now;
    };

    struct OpusApi {
        using CreateFn = void *(*)(int32_t fs, int channels, int application, int *error);
        using CtlFn = int (*)(void *st, int request, ...);
        using EncodeFn = int32_t (*)(void *st, const int16_t *pcm, int frame_size, unsigned char *data, int32_t max_data_bytes);
        using DestroyFn = void (*)(void *st);

        void *handle = nullptr;
        CreateFn create = nullptr;
        CtlFn ctl = nullptr;
        EncodeFn encode = nullptr;
        DestroyFn destroy = nullptr;
        bool ready = false;

        OpusApi() {
            handle = dlopen("libopus.so.0", RTLD_LAZY | RTLD_LOCAL);
            if (!handle) handle = dlopen("libopus.so", RTLD_LAZY | RTLD_LOCAL);
            if (!handle) return;
            create = reinterpret_cast<CreateFn>(dlsym(handle, "opus_encoder_create"));
            ctl = reinterpret_cast<CtlFn>(dlsym(handle, "opus_encoder_ctl"));
            encode = reinterpret_cast<EncodeFn>(dlsym(handle, "opus_encode"));
            destroy = reinterpret_cast<DestroyFn>(dlsym(handle, "opus_encoder_destroy"));
            ready = (create && ctl && encode && destroy);
        }

        static const OpusApi &instance() {
            static OpusApi api;
            return api;
        }
    };

    static uint32_t oggCrc(const uint8_t *data, size_t len) {
        static const auto table = []() {
            std::vector<uint32_t> t(256, 0);
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t r = i << 24;
                for (int b = 0; b < 8; ++b) {
                    r = (r & 0x80000000U) ? ((r << 1) ^ 0x04C11DB7U) : (r << 1);
                }
                t[i] = r;
            }
            return t;
        }();
        uint32_t crc = 0;
        for (size_t i = 0; i < len; ++i) {
            crc = (crc << 8) ^ table[((crc >> 24) & 0xFFU) ^ data[i]];
        }
        return crc;
    }

    static void appendLe16(std::vector<uint8_t> &buf, uint16_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFFU));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    }

    static void appendLe32(std::vector<uint8_t> &buf, uint32_t v) {
        for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFU));
    }

    static void appendLe64(std::vector<uint8_t> &buf, uint64_t v) {
        for (int i = 0; i < 8; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFU));
    }

    static void writeOggPage(std::ofstream &out, uint8_t headerType, uint64_t granulePos,
                             uint32_t serial, uint32_t seq, const std::vector<std::vector<uint8_t>> &packets) {
        std::vector<uint8_t> lacing;
        size_t bodyBytes = 0;
        for (const auto &pkt : packets) {
            size_t rem = pkt.size();
            while (rem >= 255) {
                lacing.push_back(255);
                rem -= 255;
            }
            lacing.push_back(static_cast<uint8_t>(rem));
            bodyBytes += pkt.size();
        }
        std::vector<uint8_t> page;
        page.reserve(27 + lacing.size() + bodyBytes);
        page.insert(page.end(), {'O', 'g', 'g', 'S'});
        page.push_back(0);  // stream_structure_version
        page.push_back(headerType);
        appendLe64(page, granulePos);
        appendLe32(page, serial);
        appendLe32(page, seq);
        appendLe32(page, 0);  // CRC placeholder at offset 22
        page.push_back(static_cast<uint8_t>(lacing.size()));
        page.insert(page.end(), lacing.begin(), lacing.end());
        for (const auto &pkt : packets) page.insert(page.end(), pkt.begin(), pkt.end());
        const uint32_t crc = oggCrc(page.data(), page.size());
        page[22] = static_cast<uint8_t>(crc & 0xFFU);
        page[23] = static_cast<uint8_t>((crc >> 8) & 0xFFU);
        page[24] = static_cast<uint8_t>((crc >> 16) & 0xFFU);
        page[25] = static_cast<uint8_t>((crc >> 24) & 0xFFU);
        out.write(reinterpret_cast<const char *>(page.data()), static_cast<std::streamsize>(page.size()));
    }

    static bool writeOpusAtomic(const std::filesystem::path &path, const PcmBuffer &pcm, uint32_t serial) {
        const auto &opus = OpusApi::instance();
        if (!opus.ready) return false;
        constexpr int32_t kOpusAppVoip = 2048;
        constexpr int kOpusSetBitrate = 4002;
        constexpr int kOpusGetLookahead = 4027;
        constexpr int kFrameSamples = 320;      // 20 ms @ 16 kHz
        constexpr uint64_t kGranuleStep = 960;  // 20 ms @ 48 kHz

        int err = 0;
        void *enc = opus.create(static_cast<int32_t>(kSampleRate), 1, kOpusAppVoip, &err);
        if (!enc || err != 0) {
            if (enc) opus.destroy(enc);
            return false;
        }
        opus.ctl(enc, kOpusSetBitrate, static_cast<int32_t>(24000));
        int32_t lookahead16k = 104;
        opus.ctl(enc, kOpusGetLookahead, &lookahead16k);
        const uint16_t preSkip48k = static_cast<uint16_t>(std::max<int32_t>(0, lookahead16k) * 3);

        std::filesystem::path tmp = path;
        tmp += ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            opus.destroy(enc);
            return false;
        }

        // Page 0: OpusHead (RFC 7845)
        std::vector<uint8_t> head;
        head.reserve(19);
        const char headMagic[8] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'};
        head.insert(head.end(), headMagic, headMagic + 8);
        head.push_back(1);  // version
        head.push_back(1);  // channels
        appendLe16(head, preSkip48k);
        appendLe32(head, static_cast<uint32_t>(kSampleRate));
        appendLe16(head, 0);  // output gain
        head.push_back(0);    // channel mapping family
        writeOggPage(out, 0x02, 0, serial, 0, {head});

        // Page 1: OpusTags
        std::vector<uint8_t> tags;
        const char tagsMagic[8] = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'};
        const std::string vendor = "thinksmart-wakeword";
        tags.insert(tags.end(), tagsMagic, tagsMagic + 8);
        appendLe32(tags, static_cast<uint32_t>(vendor.size()));
        tags.insert(tags.end(), vendor.begin(), vendor.end());
        appendLe32(tags, 0);
        writeOggPage(out, 0x00, 0, serial, 1, {tags});

        // Audio pages (pack up to 25 frames = 500 ms per page)
        const size_t totalSamples = pcm.size();
        const size_t padTail = static_cast<size_t>(std::max<int32_t>(0, lookahead16k));
        const size_t totalWithLookahead = totalSamples + padTail;
        const size_t numFrames = (totalWithLookahead + kFrameSamples - 1) / kFrameSamples;
        const uint64_t finalGranule = static_cast<uint64_t>(preSkip48k) + static_cast<uint64_t>(totalSamples) * 3ULL;

        std::vector<int16_t> frame(kFrameSamples, 0);
        std::vector<uint8_t> packetBuf(4000);
        std::vector<std::vector<uint8_t>> pagePackets;
        uint32_t seq = 2;
        uint64_t granule = 0;

        for (size_t f = 0; f < numFrames; ++f) {
            const size_t start = f * kFrameSamples;
            std::fill(frame.begin(), frame.end(), 0);
            if (start < totalSamples) {
                const size_t avail = std::min<size_t>(kFrameSamples, totalSamples - start);
                std::memcpy(frame.data(), pcm.data() + start, avail * sizeof(int16_t));
            }
            const int32_t n = opus.encode(enc, frame.data(), kFrameSamples, packetBuf.data(),
                                          static_cast<int32_t>(packetBuf.size()));
            if (n < 0) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(tmp, ec);
                opus.destroy(enc);
                return false;
            }
            pagePackets.emplace_back(packetBuf.begin(), packetBuf.begin() + n);
            granule += kGranuleStep;
            const bool last = (f + 1 == numFrames);
            if (last || pagePackets.size() >= 25) {
                const uint8_t flags = last ? 0x04 : 0x00;
                const uint64_t pageGranule = last ? finalGranule : granule;
                writeOggPage(out, flags, pageGranule, serial, seq++, pagePackets);
                pagePackets.clear();
            }
        }

        opus.destroy(enc);
        out.close();
        if (!out) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            return false;
        }
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
        return true;
    }

    static bool writeWavAtomic(const std::filesystem::path &path, const PcmBuffer &pcm) {
        const uint32_t sampleRate = static_cast<uint32_t>(kSampleRate);
        const uint32_t dataBytes = static_cast<uint32_t>(pcm.size() * sizeof(Sample));
        std::filesystem::path tmp = path;
        tmp += ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        auto write32 = [&](uint32_t v) {
            char b[4] = {char(v), char(v >> 8), char(v >> 16), char(v >> 24)};
            out.write(b, 4);
        };
        auto write16 = [&](uint16_t v) {
            char b[2] = {char(v), char(v >> 8)};
            out.write(b, 2);
        };
        out.write("RIFF", 4);
        write32(36 + dataBytes);
        out.write("WAVEfmt ", 8);
        write32(16);
        write16(1);
        write16(1);
        write32(sampleRate);
        write32(sampleRate * 2);
        write16(2);
        write16(16);
        out.write("data", 4);
        write32(dataBytes);
        out.write(reinterpret_cast<const char *>(pcm.data()), static_cast<std::streamsize>(dataBytes));
        out.close();
        if (!out) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            return false;
        }
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
        return true;
    }

    std::string makeBaseName(const Item &item) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            item.now.time_since_epoch())
                            .count();
        const std::time_t secs = static_cast<std::time_t>(ms / 1000);
        int millis = static_cast<int>(ms % 1000);
        if (millis < 0) millis += 1000;
        std::tm tm{};
        localtime_r(&secs, &tm);
        char stamp[80];
        std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d-%03d",
                      tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                      tm.tm_hour, tm.tm_min, tm.tm_sec, millis);
        std::string base = stamp;
        if (base == lastStamp_) {
            ++sameStampSeq_;
            base += "-" + std::to_string(sameStampSeq_);
        } else {
            lastStamp_ = base;
            sameStampSeq_ = 0;
        }
        if (item.segment.hit) {
            if (item.segment.hasPeakScore) {
                char suffix[32];
                std::snprintf(suffix, sizeof(suffix), "_wake_%.2f", item.segment.peakScore);
                return base + suffix;
            }
            return base + "_wake_noscore";
        }
        return base + "_energy";
    }

    static bool isManagedAudio(const std::string &name) {
        const auto endsWith = [&](const char *ext) {
            const size_t n = std::strlen(ext);
            return name.size() > n && name.compare(name.size() - n, n, ext) == 0;
        };
        return endsWith(".opus") || endsWith(".wav");
    }

    void pruneToLimit(const std::filesystem::path &keep) {
        namespace fs = std::filesystem;
        std::error_code ec;
        struct Entry {
            fs::path path;
            std::string name;
            uint64_t size = 0;
        };
        std::vector<Entry> files;
        uint64_t total = 0;
        for (const auto &entry : fs::directory_iterator(dir_, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            const auto name = entry.path().filename().string();
            if (!isManagedAudio(name)) continue;
            const uint64_t sz = entry.file_size(ec);
            if (ec) {
                ec.clear();
                continue;
            }
            total += sz;
            files.push_back({entry.path(), name, sz});
        }
        if (total <= maxBytes_) return;
        std::sort(files.begin(), files.end(), [](const Entry &a, const Entry &b) {
            return a.name < b.name;
        });
        for (const auto &f : files) {
            if (total <= maxBytes_) break;
            if (f.path == keep && files.size() > 1) continue;
            std::error_code rmEc;
            if (fs::remove(f.path, rmEc) && !rmEc) {
                total = (total > f.size) ? (total - f.size) : 0;
            }
        }
    }

    void writeItem(const Item &item) {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(dir_, ec);
        if (ec) return;
        const std::string base = makeBaseName(item);
        const uint32_t serial = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(item.now.time_since_epoch()).count()) ^
            (++serialSeq_ * 2654435761U);
        const fs::path opusPath = fs::path(dir_) / (base + ".opus");
        if (writeOpusAtomic(opusPath, item.segment.pcm, serial)) {
            pruneToLimit(opusPath);
            return;
        }
        const fs::path wavPath = fs::path(dir_) / (base + ".wav");
        if (writeWavAtomic(wavPath, item.segment.pcm)) {
            pruneToLimit(wavPath);
        }
    }

    void loop() {
        for (;;) {
            Item item;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (stopping_) break;
                    continue;
                }
                item = std::move(queue_.front());
                queue_.pop_front();
            }
            writeItem(item);
        }
    }

    std::string dir_;
    uint64_t maxBytes_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    bool stopping_ = false;
    std::thread worker_;
    std::string lastStamp_;
    unsigned sameStampSeq_ = 0;
    uint32_t serialSeq_ = 0;
};

}  // namespace wake
