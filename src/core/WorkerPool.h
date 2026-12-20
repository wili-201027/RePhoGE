#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace engine {

class WorkerPool {
public:
    static WorkerPool& instance() {
        static WorkerPool pool;
        return pool;
    }

    template <typename Function>
    void parallelFor(
        std::size_t count,
        std::size_t parallelThreshold,
        Function&& function) {
        if (count == 0) return;
        // Nested calls, small jobs and single-core fallbacks all run inline.
        // The serial paths mark the thread as a worker so that a nested
        // parallelFor() inside `function` never re-locks invocationMutex_
        // (previously a self-deadlock on 1-CPU machines or count < threshold).
        if (inWorkerThread_ || count < parallelThreshold) {
            runSerial(count, function);
            return;
        }

        std::lock_guard<std::mutex> invocationLock(invocationMutex_);
        if (threads_.empty()) startWorkers();
        if (threads_.empty()) {
            runSerial(count, function);
            return;  // BUGFIX: without this the tasks ran a second time below.
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            task_ = std::forward<Function>(function);
            taskCount_ = count;
            nextTask_.store(0, std::memory_order_relaxed);
            taskError_ = nullptr;
            activeWorkers_ = threads_.size();
            ++generation_;
        }
        workAvailable_.notify_all();

        executeTasks();
        {
            std::unique_lock<std::mutex> lock(mutex_);
            allWorkersDone_.wait(lock, [this]() {
                return activeWorkers_ == 0;
            });
            task_ = {};
            if (taskError_) std::rethrow_exception(taskError_);
        }
    }

private:
    WorkerPool() = default;

    template <typename Function>
    static void runSerial(std::size_t count, Function& function) {
        struct Guard {
            bool previous;
            Guard() : previous(inWorkerThread_) { inWorkerThread_ = true; }
            ~Guard() { inWorkerThread_ = previous; }
        } guard;
        for (std::size_t index = 0; index < count; ++index) {
            function(index);
        }
    }

    void startWorkers() {
        const unsigned int reportedWorkers =
            std::thread::hardware_concurrency();
        const unsigned int workerCount = std::min(
            reportedWorkers > 0 ? reportedWorkers - 1 : 0, 15u);
        if (workerCount == 0) return;
        threads_.reserve(workerCount);
        try {
            for (unsigned int i = 0; i < workerCount; ++i) {
                threads_.emplace_back([this]() { workerLoop(); });
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopping_ = true;
                ++generation_;
            }
            workAvailable_.notify_all();
            for (std::thread& thread : threads_) {
                if (thread.joinable()) thread.join();
            }
            threads_.clear();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopping_ = false;
            }
            throw;
        }
    }

    ~WorkerPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            ++generation_;
        }
        workAvailable_.notify_all();
        for (std::thread& thread : threads_) {
            if (thread.joinable()) thread.join();
        }
    }

    void workerLoop() {
        std::size_t observedGeneration = 0;
        while (true) {
            std::unique_lock<std::mutex> lock(mutex_);
            workAvailable_.wait(lock, [this, observedGeneration]() {
                return stopping_ || generation_ != observedGeneration;
            });
            if (stopping_) return;
            observedGeneration = generation_;
            lock.unlock();

            executeTasks();

            lock.lock();
            if (--activeWorkers_ == 0) {
                allWorkersDone_.notify_one();
            }
        }
    }

    void executeTasks() {
        const bool wasInWorkerThread = inWorkerThread_;
        inWorkerThread_ = true;
        while (true) {
            const std::size_t index =
                nextTask_.fetch_add(1, std::memory_order_relaxed);
            if (index >= taskCount_) break;
            try {
                task_(index);
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!taskError_) taskError_ = std::current_exception();
                nextTask_.store(taskCount_, std::memory_order_relaxed);
                break;
            }
        }
        inWorkerThread_ = wasInWorkerThread;
    }

    std::vector<std::thread> threads_;
    std::mutex invocationMutex_;
    std::mutex mutex_;
    std::condition_variable workAvailable_;
    std::condition_variable allWorkersDone_;
    std::function<void(std::size_t)> task_;
    std::atomic<std::size_t> nextTask_{0};
    std::size_t taskCount_ = 0;
    std::size_t activeWorkers_ = 0;
    std::size_t generation_ = 0;
    std::exception_ptr taskError_;
    bool stopping_ = false;
    inline static thread_local bool inWorkerThread_ = false;
};

template <typename Function>
void parallelFor(
    std::size_t count,
    std::size_t parallelThreshold,
    Function&& function) {
    WorkerPool::instance().parallelFor(
        count, parallelThreshold, std::forward<Function>(function));
}

}
