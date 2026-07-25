// ---------------------------------------------------------------------------
// argus/core/thread_pool.hpp
//
// A fixed set of worker threads that pull tasks off a shared queue.
//
// Plain English: a small team of workers and one in-tray. Instead of hiring a
// new worker for every job (creating a thread costs roughly 50–100 microseconds
// and about 8 MB of address space), you hire N once and feed them work. With
// 4 CPU cores there is no point having 40 threads — they would spend their time
// interrupting each other rather than working.
//
// Argus uses this for neural network inference, which is the expensive stage.
// Video decoding gets a dedicated thread per camera instead, because decoding
// is a long-lived streaming job rather than a series of short tasks.
// ---------------------------------------------------------------------------
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
#  include <pthread.h>
#endif

namespace argus {

namespace detail {

/// Label a thread at the OS level so it shows up by name in htop, gdb and perf.
/// Purely a debugging aid, but an enormous one: "argus-infer-2 is pinned at
/// 100%" is a diagnosis, "thread 31847 is pinned at 100%" is a mystery.
///
/// Linux caps thread names at 15 characters plus a terminator.
inline void set_thread_name(std::thread& t, const std::string& name) {
#if defined(__linux__)
    const std::string truncated = name.substr(0, 15);
    ::pthread_setname_np(t.native_handle(), truncated.c_str());
#else
    (void)t;
    (void)name;
#endif
}

}  // namespace detail

class ThreadPool {
public:
    /// @param n_threads number of workers. 0 means "one per hardware thread".
    /// @param name      prefix used for OS-level thread names, so `htop` and
    ///                  `perf` show "argus-infer-0" instead of an anonymous TID.
    explicit ThreadPool(std::size_t n_threads = 0, std::string name = "worker") {
        if (n_threads == 0) {
            n_threads = std::thread::hardware_concurrency();
            if (n_threads == 0) {
                n_threads = 1;  // hardware_concurrency() may legitimately return 0
            }
        }

        workers_.reserve(n_threads);
        for (std::size_t i = 0; i < n_threads; ++i) {
            workers_.emplace_back([this] { worker_loop(); });
            detail::set_thread_name(workers_.back(),
                                    name + "-" + std::to_string(i));
        }
    }

    ThreadPool(const ThreadPool&)            = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&)                 = delete;
    ThreadPool& operator=(ThreadPool&&)      = delete;

    ~ThreadPool() { shutdown(); }

    /// Queue a task and get a future for its result.
    ///
    /// The future matters for error handling: if the task throws, the exception
    /// is captured and rethrown when the caller calls .get(). An exception
    /// escaping a raw std::thread calls std::terminate and kills the process.
    template <typename F, typename... Args>
    auto submit(F&& f, Args&&... args)
        -> std::future<std::invoke_result_t<F, Args...>> {
        using Result = std::invoke_result_t<F, Args...>;

        auto task = std::make_shared<std::packaged_task<Result()>>(
            [fn = std::forward<F>(f),
             ... a = std::forward<Args>(args)]() mutable -> Result {
                return fn(std::move(a)...);
            });

        std::future<Result> fut = task->get_future();
        {
            const std::lock_guard lock{mutex_};
            if (stopping_) {
                throw std::runtime_error{"ThreadPool::submit after shutdown"};
            }
            tasks_.emplace([task] { (*task)(); });
        }
        cv_.notify_one();
        return fut;
    }

    /// Fire-and-forget: cheaper than submit() because no future is allocated.
    /// Exceptions thrown by the task are swallowed by the worker loop.
    void post(std::function<void()> fn) {
        {
            const std::lock_guard lock{mutex_};
            if (stopping_) {
                return;
            }
            tasks_.emplace(std::move(fn));
        }
        cv_.notify_one();
    }

    /// Stop accepting work, let queued tasks finish, then join every worker.
    void shutdown() {
        {
            const std::lock_guard lock{mutex_};
            if (stopping_) {
                return;
            }
            stopping_ = true;
        }
        cv_.notify_all();

        for (auto& t : workers_) {
            if (t.joinable()) {
                t.join();
            }
        }
        workers_.clear();
    }

    [[nodiscard]] std::size_t thread_count() const noexcept { return workers_.size(); }

    [[nodiscard]] std::size_t pending() const {
        const std::lock_guard lock{mutex_};
        return tasks_.size();
    }

    /// Tasks currently executing (not merely queued).
    [[nodiscard]] std::size_t active() const noexcept {
        return active_.load(std::memory_order_relaxed);
    }

private:
    void worker_loop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock{mutex_};
                cv_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });

                if (tasks_.empty()) {
                    return;  // stopping and drained
                }

                task = std::move(tasks_.front());
                tasks_.pop();
            }

            active_.fetch_add(1, std::memory_order_relaxed);
            try {
                task();
            } catch (...) {
                // One bad task must not take down the pool. submit() callers
                // see the exception via their future; post() callers opted out.
            }
            active_.fetch_sub(1, std::memory_order_relaxed);
        }
    }

    mutable std::mutex                mutex_;
    std::condition_variable           cv_;
    std::queue<std::function<void()>> tasks_;
    std::vector<std::thread>          workers_;
    bool                              stopping_{false};
    std::atomic<std::size_t>          active_{0};
};

}  // namespace argus
