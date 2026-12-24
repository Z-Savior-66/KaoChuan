#pragma once
#include <array>
#include <cstddef>
#include <span>

namespace mouse_async {
// Owner supplies synchronization. Keeps the most recent events without heap use.
template<class T, std::size_t Capacity> class RecentEvents {
    static_assert(Capacity > 0);
    std::array<T, Capacity> entries_{};
    std::size_t head_ = 0, count_ = 0;
public:
    void push(const T& value) {
        entries_[(head_ + count_) % Capacity] = value;
        if (count_ < Capacity) ++count_;
        else head_ = (head_ + 1) % Capacity;
    }
    std::size_t drain(std::span<T> output) {
        const auto n = output.size() < count_ ? output.size() : count_;
        for (std::size_t i = 0; i < n; ++i) output[i] = entries_[(head_ + i) % Capacity];
        head_ = (head_ + n) % Capacity; count_ -= n;
        return n;
    }
};
}
