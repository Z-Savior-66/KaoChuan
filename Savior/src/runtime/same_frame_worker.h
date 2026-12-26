#pragma once

#include <condition_variable>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <thread>
#include <memory>

namespace runtime {
// The detector submits only an image it has selected. Its future belongs to
// that image; there is no lookup of another worker's latest result at join.
template<class Result> class SameFrameWorker {
public:
    SameFrameWorker() : thread_([this]{run();}) {}
    ~SameFrameWorker() {
        {std::lock_guard lock(mutex_); stopping_=true;cancelPending();}
        cv_.notify_one(); thread_.join();
    }
    std::future<Result> submit(std::function<Result()> work) {
        Task task{std::move(work),std::make_shared<std::promise<Result>>()};
        auto result=task.completion->get_future();
        {std::lock_guard lock(mutex_);cancelPending();pending_=std::move(task);}
        cv_.notify_one(); return result;
    }
private:
    struct Task {std::function<Result()> work;std::shared_ptr<std::promise<Result>> completion;};
    void cancelPending() {
        if(pending_)pending_->completion->set_exception(std::make_exception_ptr(
            std::future_error(std::future_errc::broken_promise)));
        pending_.reset();
    }
    void run() {
        for(;;){
            std::unique_lock lock(mutex_);
            cv_.wait(lock,[&]{return stopping_||pending_.has_value();});
            if(stopping_)return;
            auto task=std::move(*pending_);pending_.reset();lock.unlock();
            try{task.completion->set_value(task.work());}
            catch(...){task.completion->set_exception(std::current_exception());}
        }
    }
    std::mutex mutex_;std::condition_variable cv_;
    bool stopping_=false;
    std::optional<Task> pending_;
    std::thread thread_;
};
}
