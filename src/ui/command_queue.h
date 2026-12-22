#pragma once

// The control requests on their way from the server threads to the UI
// thread and back. No window and no sockets here: unit tests drive it.

#include "support/json.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

struct ControlRequest {
    std::string command;
    sosip::json::Value args; // object; empty object when absent
    int status = 200;
    std::string body = "{}";
    bool done = false;
    bool abandoned = false; // nobody waits any more: must not be carried out
};
using ControlRequestPtr = std::shared_ptr<ControlRequest>;

class CommandQueue {
public:
    enum class Outcome { Done, Stopped, TimedOut };

    // Server threads: queue a request, then wait for its reply. Gives up
    // on stop(), when *cancel becomes true (looked at every 100 ms), or
    // after the timeout. A request given up before the UI thread took it
    // is never carried out: the caller was told that it failed.
    void push(const ControlRequestPtr &request) {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.push_back(request);
    }
    Outcome wait(const ControlRequestPtr &request, std::chrono::milliseconds timeout,
                 const std::atomic<bool> *cancel = nullptr) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::unique_lock<std::mutex> lock(mutex_);
        while (!request->done) {
            const auto now = std::chrono::steady_clock::now();
            const bool stop = stopped_ || (cancel && cancel->load());
            if (stop || now >= deadline) {
                request->abandoned = true;
                return stop ? Outcome::Stopped : Outcome::TimedOut;
            }
            const auto slice = now + std::chrono::milliseconds(100);
            cv_.wait_until(lock, slice < deadline ? slice : deadline);
        }
        return Outcome::Done;
    }

    // UI thread: the next request somebody still waits for, or null.
    ControlRequestPtr take() {
        std::lock_guard<std::mutex> lock(mutex_);
        while (!pending_.empty()) {
            ControlRequestPtr request = std::move(pending_.front());
            pending_.pop_front();
            if (!request->abandoned)
                return request;
        }
        return nullptr;
    }
    bool abandoned(const ControlRequestPtr &request) {
        std::lock_guard<std::mutex> lock(mutex_);
        return request->abandoned;
    }
    void reply(const ControlRequestPtr &request, int status, std::string body) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            request->status = status;
            request->body = std::move(body);
            request->done = true;
        }
        cv_.notify_all();
    }

    void start() {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = false;
    }
    // Every waiting request gives up now; later ones do so at once.
    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopped_ = true;
            pending_.clear();
        }
        cv_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<ControlRequestPtr> pending_;
    bool stopped_ = false;
};
