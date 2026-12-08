#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include <GLFW/glfw3.h>

// Functions posted from any thread, executed on the UI thread by drain().
class MainQueue {
public:
    void post(std::function<void()> fn) {
        {
            std::lock_guard lk(m_);
            q_.push_back(std::move(fn));
        }
        glfwPostEmptyEvent();  // wake the UI loop
    }
    // Returns number of tasks run.
    size_t drain() {
        std::vector<std::function<void()>> local;
        {
            std::lock_guard lk(m_);
            local.swap(q_);
        }
        for (auto& f : local) f();
        return local.size();
    }

private:
    std::mutex m_;
    std::vector<std::function<void()>> q_;
};

class ThreadPool {
public:
    explicit ThreadPool(int n) {
        for (int i = 0; i < n; i++) workers_.emplace_back([this] { loop(); });
    }
    ~ThreadPool() { shutdown(); }

    void submit(std::function<void()> fn) {
        {
            std::lock_guard lk(m_);
            if (stop_) return;
            jobs_.push_back(std::move(fn));
        }
        cv_.notify_one();
    }

    void shutdown() {
        {
            std::lock_guard lk(m_);
            if (stop_ && workers_.empty()) return;
            stop_ = true;
            jobs_.clear();
        }
        cv_.notify_all();
        for (auto& t : workers_)
            if (t.joinable()) t.join();
        workers_.clear();
    }

private:
    void loop() {
        while (true) {
            std::function<void()> job;
            {
                std::unique_lock lk(m_);
                cv_.wait(lk, [&] { return stop_ || !jobs_.empty(); });
                if (stop_) return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            job();
        }
    }

    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    std::vector<std::thread> workers_;
    bool stop_ = false;
};
