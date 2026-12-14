/**
 * @file event_loop.hpp
 * @brief Single-threaded event loop that owns all hub state.
 *
 * Threading model of the Domi Hub (docs/04_Main_Unit.md):
 *  - I/O threads (serial readers, TCP server, HTTP server) never touch state.
 *    They post() closures to this loop.
 *  - All registry / automation / bus bookkeeping runs on the loop thread,
 *    so no locks are needed in the business logic.
 *  - HTTP handlers that need an answer use call() which blocks the HTTP
 *    thread until the loop has run the closure.
 */
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <queue>
#include <thread>

namespace domi {

using Clock = std::chrono::steady_clock;
using Task = std::function<void()>;
using TimerId = uint64_t;

class EventLoop {
public:
    /** Queue a task (thread safe). */
    void post(Task t);

    /** Run @p fn on the loop and wait for its result (thread safe, must not be called from the loop). */
    template <typename F>
    auto call(F fn) -> decltype(fn())
    {
        using R = decltype(fn());
        auto p = std::make_shared<std::promise<R>>();
        auto fut = p->get_future();
        post([p, fn]() mutable {
            try {
                if constexpr (std::is_void_v<R>) {
                    fn();
                    p->set_value();
                } else {
                    p->set_value(fn());
                }
            } catch (...) {
                p->set_exception(std::current_exception());
            }
        });
        return fut.get();
    }

    /** One-shot timer (loop thread only). Returns an id usable with cancel(). */
    TimerId after(std::chrono::milliseconds delay, Task t);
    /** Repeating timer (loop thread only). */
    TimerId every(std::chrono::milliseconds period, Task t);
    void cancel(TimerId id);

    /** Runs until stop(). */
    void run();
    void stop();
    bool inLoopThread() const { return std::this_thread::get_id() == loop_thread_; }

    /** Monotonic milliseconds since loop creation. */
    static uint64_t nowMs();

private:
    struct Timer {
        Clock::time_point when;
        std::chrono::milliseconds period{0};
        Task task;
    };
    std::mutex mu_;
    std::condition_variable cv_;
    std::queue<Task> tasks_;
    std::map<TimerId, Timer> timers_;
    TimerId next_id_ = 1;
    bool stop_ = false;
    std::thread::id loop_thread_;
};

} // namespace domi
