#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace engine {

// Fixed-size CPU pool with independent task groups. A caller participates in
// its own group while worker threads service groups from a shared queue.
// Nested parallelFor calls execute serially to prevent recursive pool starvation.
class WorkerPool {
    struct TaskGroup {
        TaskGroup(std::size_t count, std::function<void(std::size_t)> callback,
                  std::size_t helperCount)
            : taskCount(count), function(std::move(callback)), pending(helperCount + 1) {}
        const std::size_t taskCount;
        std::function<void(std::size_t)> function;
        std::atomic<std::size_t> next{0};
        std::atomic<std::size_t> pending{0};
        std::atomic<bool> cancelled{false};
        std::mutex mutex;
        std::condition_variable completed;
        std::exception_ptr error;
    };
public:
    static WorkerPool& instance() { static WorkerPool pool; return pool; }
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    // Configure before the first parallelFor. Zero explicitly requests serial mode.
    bool configure(std::size_t workerThreads) {
        std::lock_guard<std::mutex> lock(startMutex_);
        if (started_) return false;
        workerLimit_ = std::min<std::size_t>(workerThreads, 64);
        return true;
    }
    std::size_t workerCount() const noexcept {
        std::lock_guard<std::mutex> lock(startMutex_);
        return threads_.size();
    }

    template <typename Function>
    void parallelFor(std::size_t count, std::size_t threshold, Function&& callback) {
        if (!count) return;
        if (inWorkerThread_ || count < threshold) {
            runSerial(count, callback);
            return;
        }
        startWorkers();
        if (threads_.empty()) { runSerial(count, callback); return; }

        const std::size_t helpers = std::min<std::size_t>(threads_.size(), count - 1);
        auto group = std::make_shared<TaskGroup>(
            count, std::function<void(std::size_t)>(std::forward<Function>(callback)), helpers);
        std::size_t queued = 0;
        try {
            for (; queued < helpers; ++queued) {
                enqueue([group]() { executeGroup(group); finishGroup(group); });
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(group->mutex);
                group->error = std::current_exception();
            }
            group->cancelled.store(true, std::memory_order_release);
            group->pending.fetch_sub(helpers - queued, std::memory_order_acq_rel);
        }
        executeGroup(group);
        finishGroup(group);

        while (group->pending.load(std::memory_order_acquire) != 0) {
            if (tryRunOne()) continue;
            std::unique_lock<std::mutex> lock(group->mutex);
            group->completed.wait_for(lock, std::chrono::milliseconds(1), [&]() {
                return group->pending.load(std::memory_order_acquire) == 0;
            });
        }
        std::exception_ptr error;
        {
            std::lock_guard<std::mutex> lock(group->mutex);
            error = group->error;
        }
        if (error) std::rethrow_exception(error);
    }

private:
    WorkerPool() {
        const unsigned int reported = std::thread::hardware_concurrency();
        workerLimit_ = reported > 1 ? std::min<std::size_t>(reported - 1, 15) : 0;
    }
    ~WorkerPool() {
        { std::lock_guard<std::mutex> lock(queueMutex_); stopping_ = true; }
        workAvailable_.notify_all();
        for (auto& thread : threads_) if (thread.joinable()) thread.join();
    }
    struct ThreadRoleGuard {
        bool previous = inWorkerThread_;
        ThreadRoleGuard() { inWorkerThread_ = true; }
        ~ThreadRoleGuard() { inWorkerThread_ = previous; }
    };
    template <typename Function>
    static void runSerial(std::size_t count, Function& callback) {
        ThreadRoleGuard guard;
        for (std::size_t i = 0; i < count; ++i) callback(i);
    }
    void startWorkers() {
        std::lock_guard<std::mutex> lock(startMutex_);
        if (started_) return;
        started_ = true;
        if (!workerLimit_) return;
        try {
            threads_.reserve(workerLimit_);
            for (std::size_t i = 0; i < workerLimit_; ++i)
                threads_.emplace_back([this]() { workerLoop(); });
        } catch (...) {
            // Thread creation is an optimization, not a startup requirement.
            // If the OS cannot provide the requested workers, roll back cleanly
            // and keep the caller-thread implementation fully functional.
            { std::lock_guard<std::mutex> qlock(queueMutex_); stopping_ = true; }
            workAvailable_.notify_all();
            for (auto& thread : threads_)
                if (thread.joinable()) thread.join();
            threads_.clear();
            { std::lock_guard<std::mutex> qlock(queueMutex_); stopping_ = false; }
            workerLimit_ = 0;
        }
    }
    void enqueue(std::function<void()> job) {
        { std::lock_guard<std::mutex> lock(queueMutex_); queue_.push_back(std::move(job)); }
        workAvailable_.notify_one();
    }
    bool tryRunOne() {
        std::function<void()> job;
        { std::lock_guard<std::mutex> lock(queueMutex_);
          if (queue_.empty()) return false;
          job = std::move(queue_.front()); queue_.pop_front(); }
        job();
        return true;
    }
    void workerLoop() {
        ThreadRoleGuard role;
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(queueMutex_);
                workAvailable_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) return;
                job = std::move(queue_.front()); queue_.pop_front();
            }
            job();
        }
    }
    static void executeGroup(const std::shared_ptr<TaskGroup>& group) {
        ThreadRoleGuard role;
        while (!group->cancelled.load(std::memory_order_acquire)) {
            const std::size_t index = group->next.fetch_add(1, std::memory_order_relaxed);
            if (index >= group->taskCount) break;
            try { group->function(index); }
            catch (...) {
                { std::lock_guard<std::mutex> lock(group->mutex);
                  if (!group->error) group->error = std::current_exception(); }
                group->cancelled.store(true, std::memory_order_release);
                break;
            }
        }
    }
    static void finishGroup(const std::shared_ptr<TaskGroup>& group) {
        group->pending.fetch_sub(1, std::memory_order_acq_rel);
        group->completed.notify_all();
    }

    mutable std::mutex startMutex_;
    bool started_ = false;
    std::size_t workerLimit_ = 0;
    std::vector<std::thread> threads_;
    std::mutex queueMutex_;
    std::condition_variable workAvailable_;
    std::deque<std::function<void()>> queue_;
    bool stopping_ = false;
    inline static thread_local bool inWorkerThread_ = false;
};

template <typename Function>
void parallelFor(std::size_t count, std::size_t threshold, Function&& function) {
    WorkerPool::instance().parallelFor(count, threshold, std::forward<Function>(function));
}
} // namespace engine
