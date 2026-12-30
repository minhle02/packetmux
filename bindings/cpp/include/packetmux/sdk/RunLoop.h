#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "packetmux/sdk/Async.h"
#include "packetmux/sdk/EventLoop.h"

namespace packetmux::sdk {

/**
 * An event loop on one thread, with only the standard library. It runs tasks
 * and timers. It cannot wait on sockets, so a transport does its own I/O and
 * posts what arrives: see PushTransport.
 */
class RunLoop final : public EventLoop {
 public:
  RunLoop() = default;
  ~RunLoop() override;

  // Runs on the calling thread until stop().
  void run();
  // Safe to call from any thread, and before run().
  void stop();

  // Runs until the task ends. Returns its result, or throws its error. Other
  // tasks stop where they are, so close clients and servers inside the task.
  template <typename T>
  T runUntilComplete(Task<T> i_task) {
    const JoinHandle<T> handle = Async::spawn(*this, std::move(i_task));
    const JoinHandle<void> watcher =
        Async::spawn(*this, stopAfter(handle.finished()));
    run();
    watcher
        .cancelNow();  // both are still going if something else called stop()
    handle.cancelNow();
    return handle.takeResult();
  }

  void post(Callback i_callback) override;
  uint64_t startTimer(const uint64_t i_delayMs, Callback i_callback) override;
  void cancelTimer(const uint64_t i_timerId) override;

 private:
  using TimePoint = std::chrono::steady_clock::time_point;

  Task<void> stopAfter(const Signal& i_finished);
  std::deque<Callback> takeReady();
  void runDueTimers();

  std::mutex m_mutex;  // guards m_ready and m_stopping
  std::condition_variable m_wake;
  std::deque<Callback> m_ready;
  bool m_stopping = false;

  std::map<std::pair<TimePoint, uint64_t>, Callback> m_timers;
  std::unordered_map<uint64_t, TimePoint> m_timerDeadlines;
  uint64_t m_nextTimerId = 1U;
};

}  // namespace packetmux::sdk
