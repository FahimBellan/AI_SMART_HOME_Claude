/**
 * @file event_loop.cpp
 * @brief EventLoop implementation. Exceptions thrown by tasks are logged and
 *        never kill the loop (fault isolation).
 */
#include "event_loop.hpp"
#include "log.hpp"

#include <exception>
#include <vector>

namespace domi {

uint64_t EventLoop::nowMs()
{
    static const Clock::time_point start = Clock::now();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
}

void EventLoop::post(Task t)
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        tasks_.push(std::move(t));
    }
    cv_.notify_one();
}

TimerId EventLoop::after(std::chrono::milliseconds delay, Task t)
{
    std::lock_guard<std::mutex> lk(mu_);
    const TimerId id = next_id_++;
    timers_[id] = Timer{Clock::now() + delay, std::chrono::milliseconds(0), std::move(t)};
    cv_.notify_one();
    return id;
}

TimerId EventLoop::every(std::chrono::milliseconds period, Task t)
{
    std::lock_guard<std::mutex> lk(mu_);
    const TimerId id = next_id_++;
    timers_[id] = Timer{Clock::now() + period, period, std::move(t)};
    cv_.notify_one();
    return id;
}

void EventLoop::cancel(TimerId id)
{
    std::lock_guard<std::mutex> lk(mu_);
    timers_.erase(id);
}

void EventLoop::stop()
{
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
}

static void runSafely(const Task &t)
{
    try {
        t();
    } catch (const std::exception &e) {
        LOGE("loop", "unhandled exception in task: %s", e.what());
    } catch (...) {
        LOGE("loop", "unhandled non-standard exception in task");
    }
}

void EventLoop::run()
{
    loop_thread_ = std::this_thread::get_id();
    for (;;) {
        std::vector<Task> ready;
        {
            std::unique_lock<std::mutex> lk(mu_);
            if (stop_) return;
            auto next = Clock::now() + std::chrono::seconds(1);
            for (auto &kv : timers_) {
                if (kv.second.when < next) next = kv.second.when;
            }
            if (tasks_.empty()) {
                cv_.wait_until(lk, next, [this] { return stop_ || !tasks_.empty(); });
            }
            if (stop_) return;
            while (!tasks_.empty()) {
                ready.push_back(std::move(tasks_.front()));
                tasks_.pop();
            }
            const auto now = Clock::now();
            for (auto it = timers_.begin(); it != timers_.end();) {
                if (it->second.when <= now) {
                    ready.push_back(it->second.task);
                    if (it->second.period.count() > 0) {
                        it->second.when = now + it->second.period;
                        ++it;
                    } else {
                        it = timers_.erase(it);
                    }
                } else {
                    ++it;
                }
            }
        }
        for (auto &t : ready) runSafely(t);
    }
}

} // namespace domi
