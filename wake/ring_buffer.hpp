// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstddef>
#include <vector>

#include "pcm.hpp"

namespace wake {

class RingBuffer {
public:
    enum class AppendResult { Ok, Discontinuity };

    explicit RingBuffer(size_t capacity = kRingSamples);

    uint64_t generation() const { return generation_; }
    size_t capacity() const { return capacity_; }
    size_t size() const { return size_; }
    SampleIndex writeEnd() const { return end_; }
    SampleIndex oldest() const { return end_ - static_cast<SampleIndex>(size_); }

    void start(uint64_t generation);
    void breakStream();

    AppendResult append(SampleIndex first, const Sample *pcm, size_t count);

    bool retained(uint64_t generation, SampleRange range) const;
    bool read(uint64_t generation, SampleRange range, PcmBuffer &out) const;

private:
    std::vector<Sample> data_;
    size_t capacity_;
    size_t head_ = 0;
    size_t size_ = 0;
    SampleIndex end_ = 0;
    uint64_t generation_ = 0;
};

inline RingBuffer::RingBuffer(size_t capacity)
    : data_(capacity ? capacity : kRingSamples), capacity_(data_.size()) {}

inline void RingBuffer::start(uint64_t generation) {
    head_ = size_ = 0;
    end_ = 0;
    generation_ = generation;
}

inline void RingBuffer::breakStream() { start(generation_ + 1); }

inline RingBuffer::AppendResult RingBuffer::append(SampleIndex first, const Sample *pcm, size_t count) {
    if (count == 0 || !pcm) return AppendResult::Ok;
    AppendResult result = AppendResult::Ok;
    if (size_ == 0)
        end_ = first;
    else if (first != end_) {
        breakStream();
        end_ = first;
        result = AppendResult::Discontinuity;
    }
    size_t take = std::min(count, capacity_);
    const Sample *src = pcm + (count - take);
    SampleIndex begin = first + static_cast<SampleIndex>(count - take);
    size_t excess = size_ + take - capacity_;
    if (excess > 0 && excess <= size_) {
        head_ = (head_ + excess) % capacity_;
        size_ -= excess;
    }
    size_t pos = (head_ + size_) % capacity_;
    size_t chunk = std::min(take, capacity_ - pos);
    std::copy(src, src + chunk, data_.begin() + static_cast<std::ptrdiff_t>(pos));
    std::copy(src + chunk, src + take, data_.begin());
    size_ += take;
    end_ = begin + static_cast<SampleIndex>(take);
    return result;
}

inline bool RingBuffer::retained(uint64_t generation, SampleRange range) const {
    if (generation != generation_ || range.empty()) return false;
    return range.start >= oldest() && range.end <= end_;
}

inline bool RingBuffer::read(uint64_t generation, SampleRange range, PcmBuffer &out) const {
    if (!retained(generation, range)) return false;
    out.resize(range.length());
    size_t offset = static_cast<size_t>(range.start - oldest());
    size_t pos = (head_ + offset) % capacity_;
    size_t chunk = std::min(out.size(), capacity_ - pos);
    std::copy(data_.begin() + static_cast<std::ptrdiff_t>(pos),
              data_.begin() + static_cast<std::ptrdiff_t>(pos + chunk), out.begin());
    std::copy(data_.begin(), data_.begin() + static_cast<std::ptrdiff_t>(out.size() - chunk),
              out.begin() + static_cast<std::ptrdiff_t>(chunk));
    return true;
}

}  // namespace wake
