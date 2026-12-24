#pragma once
#include <algorithm>
#include <array>
#include <mutex>
#include <optional>
#include <utility>

namespace sender {
// A small, allocation-free ordering buffer for uneven desktop presentation.
// Overflow replaces the oldest queued frame; NDI's in-flight buffer is held
// separately. Capacity never grows with a slow receiver or capture stall.
template<class T, size_t Capacity=3> class CadenceQueue {
    static_assert(Capacity>0);
public:
    explicit CadenceQueue(size_t limit=Capacity) : limit_(std::clamp(limit,size_t{1},Capacity)) {}
    std::optional<T> publishAndTakeDisplaced(T value) {
        std::lock_guard lock(mutex_);
        if(closed_) return value;
        std::optional<T> displaced;
        if(size_==limit_) {
            displaced=std::move(items_[head_]);
            items_[head_].reset();
            head_=(head_+1)%Capacity;
            --size_;
        }
        items_[(head_+size_)%Capacity]=std::move(value);
        ++size_;
        return displaced;
    }
    std::optional<T> take() {
        std::lock_guard lock(mutex_);
        if(!size_) return {};
        auto result=std::move(items_[head_]);
        items_[head_].reset();
        head_=(head_+1)%Capacity;
        --size_;
        return result;
    }
    bool empty() const { std::lock_guard lock(mutex_); return size_==0; }
    void close() { std::lock_guard lock(mutex_); closed_=true; }
private:
    const size_t limit_;
    mutable std::mutex mutex_;
    std::array<std::optional<T>,Capacity> items_;
    size_t head_=0,size_=0;
    bool closed_=false;
};
}
