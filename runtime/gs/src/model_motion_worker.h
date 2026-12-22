// The thread that prepares a world's model motion (model_motion.h) while the world is drawn.
//
// The preparation reads two immutable snapshots and writes one frame of vertices. It used to go to the surface
// builder's thread, in order with that thread's draw jobs; with ray effects on, the builder is busy for most of the
// world and the GS worker ended up preparing the models itself at the world's end, or waiting for the builder. One task
// at a time: submit() waits for the previous one, which can only be a world that was never resolved.
#pragma once
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)
#include <xmmintrin.h>
#endif

#include "thread_name.h"

namespace gsr::motion {

class ModelWorker {
public:
    explicit ModelWorker(const wchar_t* name = L"ModelMotion") : name_(name) {}
    ModelWorker(const ModelWorker&) = delete;
    ModelWorker& operator=(const ModelWorker&) = delete;
    ~ModelWorker() {
        if (!thread_.joinable())
            return;
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_one();
        thread_.join();
    }
    // Runs `task` on the thread (started by the first call) with the caller's rounding and denormal mode.
    void submit(std::function<void()> task) {
        finish();
        {
            std::lock_guard lock(mutex_);
            task_ = std::move(task);
            mathMode_ = mathMode();
            busy_ = true;
        }
        if (!thread_.joinable())
            thread_ = std::thread([this] {
                nameCurrentThread(name_);
                run();
            });
        wake_.notify_one();
    }
    // Returns once no task runs; true when it had to wait. What the task wrote may be read after it. A task the thread
    // has not begun (every core of the PC busy) runs here instead of waiting for the thread to be scheduled.
    bool finish() {
        std::unique_lock lock(mutex_);
        if (!busy_)
            return false;
        if (task_) {
            auto task = std::exchange(task_, {});
            busy_ = false;
            lock.unlock();
            task();
            return true;
        }
        done_.wait(lock, [this] { return !busy_; });
        return true;
    }

private:
    static unsigned mathMode() {
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)
        return _mm_getcsr();
#else
        return 0;
#endif
    }
    static void setMathMode(unsigned mode) {
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE__)
        _mm_setcsr(mode);
#else
        (void)mode;
#endif
    }
    void run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stop_ || task_; });
            if (!task_)
                return;
            auto task = std::exchange(task_, {});
            const unsigned mode = mathMode_;
            lock.unlock();
            setMathMode(mode);
            task();
            task = {}; // the snapshots it holds, outside the lock
            lock.lock();
            busy_ = false;
            done_.notify_all();
        }
    }
    const wchar_t* name_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::function<void()> task_;
    unsigned mathMode_ = 0;
    bool busy_ = false, stop_ = false;
    std::thread thread_;
};

} // namespace gsr::motion
